// Cyber Room Measure: asistente de medicion de monitores con ASIO, rastreador acustico,
// cuenta regresiva de 5 s, medicion de retardo L/R y vista previa de curvas.
#include <juce_audio_utils/juce_audio_utils.h>
#include <deque>
#include "../Common/Dsp.h"

namespace
{
const juce::Colour purple (0xffc24dff), blue (0xff22b8ff), cyan (0xff00ffb3),
                   white (0xffe8e6f2), grey (0xff9a96ad), panel (0xff191824), edge (0xff3a3848);
constexpr int numPoints = 9, minPoints = 3;
constexpr double sweepSeconds = 5.0;
constexpr int countdownSecs = 5;

struct Spot { const char* name; float x, y; bool heightOnly; };
const Spot spots[numPoints] = {
    { "Centro: tu posicion de mezcla, a la altura de los oidos", 0.0f,  0.0f,  false },
    { "30 cm a la izquierda del centro",                        -1.0f,  0.0f,  false },
    { "30 cm a la derecha del centro",                           1.0f,  0.0f,  false },
    { "30 cm hacia adelante (hacia los monitores)",              0.0f, -1.0f,  false },
    { "30 cm hacia atras",                                       0.0f,  1.0f,  false },
    { "Centro, 20 cm mas arriba (ajusta altura)",               -0.55f,-0.55f, true  },
    { "Centro, 20 cm mas abajo (ajusta altura)",                 0.55f, 0.55f, true  },
    { "30 cm a la izquierda y 20 cm adelante",                  -1.0f, -0.7f,  false },
    { "30 cm a la derecha y 20 cm adelante",                     1.0f, -0.7f,  false } };

// Microfono de medicion inclinado: la PUNTA marca la posicion exacta
void drawMicIcon (juce::Graphics& g, float x, float y, bool inZone, bool active)
{
    const juce::Colour glow = inZone ? cyan : (active ? blue : grey);
    const auto t = juce::AffineTransform::rotation (juce::MathConstants<float>::pi * 0.25f).translated (x, y);
    juce::Path body;
    body.addRoundedRectangle (-2.5f, 0.0f, 5.0f, 34.0f, 2.0f);
    body.addRoundedRectangle (-5.0f, 34.0f, 10.0f, 46.0f, 4.0f);
    g.setColour (glow.withAlpha (0.35f));
    g.strokePath (body, juce::PathStrokeType (5.0f), t);
    g.setColour (juce::Colour (0xffc9d3e4));
    g.fillPath (body, t);
    g.setColour (glow);
    g.fillEllipse (x - 4.0f, y - 4.0f, 8.0f, 8.0f);
}

void drawPanel (juce::Graphics& g, juce::Rectangle<float> r, const juce::String& title)
{
    g.setColour (juce::Colour (0xcc11142a));
    g.fillRoundedRectangle (r, 10.0f);
    g.setGradientFill (juce::ColourGradient (blue, r.getX(), r.getY(), purple, r.getRight(), r.getBottom(), false));
    g.drawRoundedRectangle (r, 10.0f, 1.6f);
    if (title.isEmpty()) return;
    g.setColour (white);
    g.setFont (juce::Font (juce::FontOptions (15.0f, juce::Font::bold)));
    g.drawText (title, r.withHeight (26.0f).toNearestInt(), juce::Justification::centred);
}

class CyberStyle : public juce::LookAndFeel_V4
{
public:
    CyberStyle()
    {
        setColour (juce::ComboBox::backgroundColourId, juce::Colour (0xff141830));
        setColour (juce::ComboBox::outlineColourId, blue.withAlpha (0.6f));
        setColour (juce::ComboBox::textColourId, white);
        setColour (juce::PopupMenu::backgroundColourId, juce::Colour (0xff141830));
        setColour (juce::PopupMenu::highlightedBackgroundColourId, purple.withAlpha (0.6f));
        setColour (juce::Label::textColourId, white);
        setColour (juce::Slider::thumbColourId, white);
        setColour (juce::Slider::trackColourId, blue);
        setColour (juce::Slider::backgroundColourId, juce::Colour (0xff2a2d48));
        setColour (juce::TextButton::textColourOffId, white);
        setColour (juce::TextButton::textColourOnId, white);
    }
    void drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour&, bool over, bool down) override
    {
        const auto r = b.getLocalBounds().toFloat().reduced (1.0f);
        const bool pink = b.getComponentID() == "pink" || b.getToggleState();
        const auto col = pink ? purple : blue;
        g.setColour (col.withAlpha (down ? 0.55f : (b.getToggleState() ? 0.50f : (over ? 0.35f : 0.18f))));
        g.fillRoundedRectangle (r, r.getHeight() * 0.5f);
        g.setColour (col);
        g.drawRoundedRectangle (r, r.getHeight() * 0.5f, 1.4f);
    }
};
}

class MeasureComponent : public juce::Component,
                         private juce::AudioIODeviceCallback,
                         private juce::Timer
{
public:
    MeasureComponent()
    {
        setLookAndFeel (&style);
        setOpaque (true);
        logStep ("Inicio de la aplicacion 1.2");
        devices.initialise (2, 2, nullptr, true);

        for (auto* c : { &typeBox, &outBox, &inBox, &rateBox, &bufferBox, &micChannel })
            addAndMakeVisible (*c);
        micChannel.addItem ("1a entrada activa", 1);
        micChannel.addItem ("2a entrada activa", 2);
        micChannel.setSelectedId (1);
        for (auto* t : devices.getAvailableDeviceTypes())
            typeBox.addItem (t->getTypeName(), typeBox.getNumItems() + 1);
        typeBox.onChange = [this] { typeChosen(); };
        outBox.onChange = [this] { deviceChosen (true); };
        inBox.onChange = [this] { deviceChosen (false); };
        rateBox.onChange = [this] { formatChosen(); };
        bufferBox.onChange = [this] { formatChosen(); };
        testButton.onClick = [this] { if (mode.load() == idle) devices.playTestSound(); };
        addAndMakeVisible (testButton);
        refreshDeviceBoxes();

        clickVolume.setSliderStyle (juce::Slider::LinearHorizontal);
        clickVolume.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        clickVolume.setRange (0.1, 3.0, 0.01);
        clickVolume.setValue (1.0);
        clickVolume.onValueChange = [this] { clickGain = (float) clickVolume.getValue(); };
        addAndMakeVisible (clickVolume);

        trackButton.setClickingTogglesState (true);
        trackButton.onClick = [this] { toggleTracking(); };
        setCenterButton.onClick = [this] { captureCenterReference(); };
        autoMeasureButton.setClickingTogglesState (true);
        autoMeasureButton.setComponentID ("pink");
        resetButton.setComponentID ("pink");
        for (auto* b : { &trackButton, &setCenterButton, &autoMeasureButton, &noiseButton, &calButton,
                         &measureButton, &undoButton, &saveButton, &resetButton })
            addAndMakeVisible (*b);

        noiseButton.setClickingTogglesState (true);
        noiseButton.onClick = [this]
        {
            const int m = mode.load();
            if (m == sweeping || m == countdown) { noiseButton.setToggleState (false, juce::dontSendNotification); return; }
            if (noiseButton.getToggleState())
            {
                trackButton.setToggleState (false, juce::dontSendNotification);
                mode = noise;
                say ("Ruido rosa activo: ajusta a -30 a -15 dBFS y detenlo.");
            }
            else
            {
                mode = idle;
            }
        };
        calButton.onClick = [this] { loadMicCalibration(); };
        measureButton.onClick = [this]
        {
            if (mode.load() == countdown)
            {
                mode = idle;
                trackButton.setToggleState (false, juce::dontSendNotification);
                say ("Cuenta regresiva cancelada.");
                return;
            }
            startMeasurement();
        };
        undoButton.onClick = [this]
        {
            const int m = mode.load();
            if (m == sweeping || m == countdown || left.empty()) return;
            left.pop_back();
            right.pop_back();
            if (! pointDelaysMs.empty()) pointDelaysMs.pop_back();
            updatePreviewProfile();
            say ("Punto borrado. Vuelve a medirlo.");
        };
        saveButton.onClick = [this] { saveProfile(); };
        resetButton.onClick = [this]
        {
            const int m = mode.load();
            if (m == sweeping || m == countdown) return;
            left.clear();
            right.clear();
            pointDelaysMs.clear();
            hasCenterRef = false;
            previewProfile = {};
            say ("Medicion reiniciada.");
        };

        say ("Activa +48V. Baja monitores. Cierra REAPER.");
        devices.addAudioCallback (this);
        setSize (1344, 724);
        startTimerHz (30);
    }

    ~MeasureComponent() override
    {
        stopTimer();
        devices.removeAudioCallback (this);
        setLookAndFeel (nullptr);
    }

    void paint (juce::Graphics& g) override
    {
        g.setGradientFill (juce::ColourGradient (juce::Colour (0xff0d1230), 0, 0,
                                                 juce::Colour (0xff1c0d2e), (float) getWidth(), (float) getHeight(), false));
        g.fillAll();

        g.setColour (purple);
        g.setFont (juce::Font (juce::FontOptions (31.0f, juce::Font::bold)));
        g.drawText ("CYBER ROOM PRO MEASURE", 28, 18, 424, 40, juce::Justification::centred);

        const int done = (int) left.size(), current = juce::jmin (done, numPoints - 1);
        g.setColour (white);
        g.setFont (juce::Font (juce::FontOptions (19.0f, juce::Font::bold)));
        g.drawFittedText (done < numPoints ? "Punto " + juce::String (current + 1) + " de " + juce::String (numPoints)
                                                 + ": " + spots[current].name
                                           : juce::String ("9 puntos medidos. Revisa la curva y guarda el perfil."),
                          468, 14, 846, 36, juce::Justification::centred, 1);

        drawPanel (g, { 30, 84, 414, 196 }, "CONFIGURACION DE AUDIO");
        drawPanel (g, { 30, 290, 414, 154 }, "RASTREADOR ACUSTICO");
        drawPanel (g, { 30, 454, 414, 118 }, "CONTROLES DE MEDICION");
        drawPanel (g, { 30, 578, 414, 120 }, "NIVEL Y VISTA PREVIA");

        g.setColour (white);
        g.setFont (juce::Font (juce::FontOptions (13.0f)));
        const char* labels[] = { "Audio device type:", "Output:", "Input:", "Sample rate:", "Audio buffer size:", "Microfono:" };
        for (int i = 0; i < 6; ++i)
            g.drawText (labels[i], 50, 112 + i * 27, 120, 22, juce::Justification::centredLeft);
        g.drawText ("VOLUMEN CLIC", 30, 312, 414, 14, juce::Justification::centred);

        // Nivel de entrada
        const float db = juce::Decibels::gainToDecibels (level.load(), -60.0f);
        g.drawText ("Entrada: " + juce::String (db, 1) + " dBFS (-30 a -15)", 30, 602, 414, 16, juce::Justification::centred);
        g.setColour (juce::Colour (0xff23263f));
        g.fillRect (50, 621, 374, 9);
        g.setColour (db > -3.0f ? juce::Colours::red : blue);
        g.fillRect (50.0f, 621.0f, 374.0f * juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f), 9.0f);
        g.fillRect (357.0f, 118.0f + 27.0f, 66.0f * juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f), 8.0f);

        drawPreviewGraph (g, { 50.0f, 635.0f, 374.0f, 57.0f });
        drawRoom (g, done, current);

        g.setColour (white);
        g.setFont (juce::Font (juce::FontOptions (12.5f)));
        g.drawFittedText (status, 30, 700, 414, 22, juce::Justification::centred, 2, 0.8f);
    }

    static juce::Point<float> toScreen (float x, float y)
    {
        return { 890.0f + x * 230.0f, 418.0f + y * (y < 0.0f ? 184.0f : 224.0f) };
    }

    void drawRoom (juce::Graphics& g, int done, int current)
    {
        const juce::Rectangle<float> room (470, 56, 842, 652);
        drawPanel (g, room, {});
        g.setColour (blue.withAlpha (0.12f));
        for (float x = 506; x < 1310; x += 48) g.drawVerticalLine ((int) x, room.getY() + 8, room.getBottom() - 8);
        for (float y = 82; y < 708; y += 48)   g.drawHorizontalLine ((int) y, room.getX() + 8, room.getRight() - 8);
        g.setColour (blue.withAlpha (0.28f));
        for (float r : { 46.0f, 92.0f, 138.0f, 184.0f, 230.0f })
            g.drawEllipse (890.0f - r, 418.0f - r, r * 2, r * 2, 1.2f);

        g.setColour (grey);
        g.setFont (juce::Font (juce::FontOptions (13.0f)));
        g.drawText ("VISTA DESDE ARRIBA (Triangulo equilatero 1.10 m)", 470, 66, 842, 18, juce::Justification::centred);

        const float dashes[] = { 8.0f, 5.0f };
        g.setColour (blue);
        g.drawDashedLine ({ 668, 171, 1114, 171 }, dashes, 2, 1.8f);
        g.drawDashedLine ({ 656, 196, 880, 408 }, dashes, 2, 1.8f);
        g.drawDashedLine ({ 1124, 196, 900, 408 }, dashes, 2, 1.8f);
        g.setFont (juce::Font (juce::FontOptions (13.0f, juce::Font::bold)));
        g.drawText ("1.10 m (110 cm)", 820, 148, 140, 18, juce::Justification::centred);
        g.drawText ("1.10 m (110 cm)", 604, 309, 130, 18, juce::Justification::centred);
        g.drawText ("1.10 m (110 cm)", 1046, 309, 130, 18, juce::Justification::centred);

        for (float x : { 611.0f, 1119.0f })
        {
            g.setColour (blue);
            g.drawRoundedRectangle (x, 130, 50, 72, 8.0f, 2.5f);
            g.drawEllipse (x + 11, 163, 28, 28, 2.5f);
            g.fillEllipse (x + 19, 171, 12, 12);
            g.setFont (juce::Font (juce::FontOptions (22.0f, juce::Font::bold)));
            g.drawText (x < 890.0f ? "L" : "R", (int) x, 134, 50, 26, juce::Justification::centred);
        }

        // Puntos 6 y 7 son de altura: se muestran en diagonal pero se miden en el centro
        const juce::Point<float> extra[] = { { 802, 334 }, { 982, 510 } };
        for (int i = 0; i < numPoints; ++i)
        {
            const auto c = spots[i].heightOnly ? extra[i - 5] : toScreen (spots[i].x, spots[i].y);
            const bool now = i == current && done < numPoints;
            const float r = now ? 22.0f : 17.0f;
            g.setColour (i < done ? purple : juce::Colour (0xff171b3a));
            g.fillEllipse (c.x - r, c.y - r, r * 2, r * 2);
            g.setColour (now ? blue : purple);
            g.drawEllipse (c.x - r, c.y - r, r * 2, r * 2, now ? 4.0f : 2.0f);
            g.setColour (white);
            g.setFont (juce::Font (juce::FontOptions (19.0f, juce::Font::bold)));
            g.drawText (juce::String (i + 1), (int) (c.x - r), (int) (c.y - r), (int) (r * 2), (int) (r * 2),
                        juce::Justification::centred);
        }

        const bool heightPoint = done < numPoints && spots[current].heightOnly;
        if (done < numPoints)
        {
            const auto target = heightPoint ? toScreen (0, 0) : toScreen (spots[current].x, spots[current].y);
            g.setColour (micInTargetZone ? cyan : blue.withAlpha (0.7f));
            g.drawEllipse (target.x - 32, target.y - 32, 64, 64, micInTargetZone ? 4.0f : 1.5f);
        }
        if (heightPoint)
        {
            g.setColour (cyan);
            g.setFont (juce::Font (juce::FontOptions (16.0f, juce::Font::bold)));
            g.drawText (juce::String ("En el centro, ") + (current == 5 ? "SUBE" : "BAJA") + " el micro 20 cm y pulsa MEDIR PUNTO",
                        470, 650, 842, 20, juce::Justification::centred);
        }

        const bool live = mode.load() == tracking;
        if (live && micSignalOk)
        {
            const auto p = toScreen (juce::jlimit (-1.6f, 1.6f, shownX), juce::jlimit (-1.1f, 1.1f, shownY));
            drawMicIcon (g, p.x, p.y, micInTargetZone, true);
        }
        else if (! live)
        {
            drawMicIcon (g, 862.0f, 446.0f, false, false);
        }

        juce::String info = "Micro X: " + juce::String (shownX * 30.0f, 0) + " cm  |  Y: "
                            + juce::String (shownY * 30.0f, 0) + " cm  |  Retardo L/R: "
                            + juce::String (liveDelayLRMs, 2) + " ms";
        if (live && ! micSignalOk) info = "Esperando los clics... sube VOLUMEN CLIC";
        else if (live && ! hasCenterRef) info = "Pon el micro en el Punto 1 y pulsa FIJAR CENTRO";
        else if (live && micInTargetZone) info = "EN POSICION - manten quieto";
        g.setColour (micInTargetZone ? cyan : white);
        g.setFont (juce::Font (juce::FontOptions (15.0f)));
        g.drawText (info, 470, 678, 842, 20, juce::Justification::centred);

        if (mode.load() == countdown)
        {
            g.setColour (juce::Colour (0xd00c0b14));
            g.fillRoundedRectangle (room, 10.0f);
            g.setColour (cyan);
            g.setFont (juce::Font (juce::FontOptions (150.0f, juce::Font::bold)));
            g.drawText (juce::String (juce::jlimit (1, countdownSecs, countdownDisplaySec.load())),
                        470, 260, 842, 200, juce::Justification::centred);
            g.setColour (white);
            g.setFont (juce::Font (juce::FontOptions (20.0f, juce::Font::bold)));
            g.drawText ("Suelta el mouse y quedate quieto...", 470, 480, 842, 30, juce::Justification::centred);
        }
    }

    void resized() override
    {
        juce::ComboBox* boxes[] = { &typeBox, &outBox, &inBox, &rateBox, &bufferBox, &micChannel };
        for (int i = 0; i < 6; ++i)
            boxes[i]->setBounds (174, 112 + i * 27, 174, 22);
        testButton.setBounds (356, 112, 68, 22);

        clickVolume.setBounds (46, 326, 382, 20);
        trackButton.setBounds (50, 350, 374, 26);
        setCenterButton.setBounds (50, 380, 374, 26);
        autoMeasureButton.setBounds (50, 410, 374, 26);

        measureButton.setBounds (50, 482, 374, 26);
        noiseButton.setBounds (50, 512, 119, 25);
        calButton.setBounds (177, 512, 119, 25);
        undoButton.setBounds (304, 512, 120, 25);
        saveButton.setBounds (50, 541, 182, 25);
        resetButton.setBounds (242, 541, 182, 25);
    }

private:
    enum Mode { idle, noise, tracking, countdown, sweeping, finished, aborted };

    void say (const juce::String& s) { status = s; repaint(); }

    //==========================================================================
    // Audio
    static void logStep (const juce::String& s)
    {
        juce::File::getSpecialLocation (juce::File::userDocumentsDirectory)
            .getChildFile ("CyberRoomMeasure_log.txt")
            .appendText (juce::Time::getCurrentTime().toString (true, true) + "  " + s + "\n");
    }

    juce::AudioIODeviceType* findDeviceType (const juce::String& name)
    {
        for (auto* t : devices.getAvailableDeviceTypes())
            if (t->getTypeName() == name) return t;
        return nullptr;
    }

    void stopAllModes()
    {
        mode = idle;
        trackButton.setToggleState (false, juce::dontSendNotification);
        noiseButton.setToggleState (false, juce::dontSendNotification);
        micSignalOk = false;
        micInTargetZone = false;
        hasCenterRef = false;
    }

    void typeChosen()
    {
        const auto name = typeBox.getText();
        stopAllModes();
        logStep ("Tipo elegido: " + name);
        if (name == "ASIO")
        {
            // ASIO: NO abrir ningun driver automaticamente (algunos cierran la aplicacion)
            devices.closeAudioDevice();
            refreshDeviceBoxes (name);
            say ("Ahora elige tu driver ASIO en Output (UMC).");
            return;
        }
        devices.setCurrentAudioDeviceType (name, true);
        refreshDeviceBoxes();
    }

    void deviceChosen (bool isOutput)
    {
        const auto typeName = typeBox.getText();
        const auto name = (isOutput ? outBox : inBox).getText();
        if (name.isEmpty()) return;
        stopAllModes();
        juce::String error;
        if (typeName == "ASIO")
        {
            logStep ("Abriendo driver ASIO: " + name);
            juce::XmlElement xml ("DEVICESETUP");
            xml.setAttribute ("deviceType", typeName);
            xml.setAttribute ("audioOutputDeviceName", name);
            xml.setAttribute ("audioInputDeviceName", name);
            error = devices.initialise (2, 2, &xml, false);
            logStep (error.isEmpty() ? "ASIO abierto correctamente" : "Error ASIO: " + error);
        }
        else
        {
            auto setup = devices.getAudioDeviceSetup();
            (isOutput ? setup.outputDeviceName : setup.inputDeviceName) = name;
            error = devices.setAudioDeviceSetup (setup, true);
        }
        refreshDeviceBoxes();
        say (error.isEmpty() ? "Dispositivo listo: " + name : "No se pudo abrir: " + error);
    }

    void formatChosen()
    {
        if (devices.getCurrentAudioDevice() == nullptr) return;
        stopAllModes();
        auto setup = devices.getAudioDeviceSetup();
        if (rateBox.getSelectedId() > 0)   setup.sampleRate = rateBox.getSelectedId();
        if (bufferBox.getSelectedId() > 0) setup.bufferSize = bufferBox.getSelectedId();
        const auto error = devices.setAudioDeviceSetup (setup, true);
        refreshDeviceBoxes();
        if (error.isNotEmpty()) say (error);
    }

    void refreshDeviceBoxes (juce::String typeName = {})
    {
        if (typeName.isEmpty()) typeName = devices.getCurrentAudioDeviceType();
        for (int i = 0; i < typeBox.getNumItems(); ++i)
            if (typeBox.getItemText (i) == typeName)
                typeBox.setSelectedItemIndex (i, juce::dontSendNotification);

        const bool open = devices.getCurrentAudioDevice() != nullptr && devices.getCurrentAudioDeviceType() == typeName;
        const auto setup = devices.getAudioDeviceSetup();
        for (auto* c : { &outBox, &inBox, &rateBox, &bufferBox })
            c->clear (juce::dontSendNotification);

        if (auto* type = findDeviceType (typeName))
        {
            type->scanForDevices();
            auto fill = [open] (juce::ComboBox& box, const juce::StringArray& names, const juce::String& chosen)
            {
                box.addItemList (names, 1);
                box.setTextWhenNothingSelected ("Elige...");
                if (open) box.setSelectedItemIndex (names.indexOf (chosen), juce::dontSendNotification);
            };
            fill (outBox, type->getDeviceNames (false), setup.outputDeviceName);
            fill (inBox, type->getDeviceNames (true), setup.inputDeviceName);
        }
        if (! open) return;
        auto* device = devices.getCurrentAudioDevice();
        for (double r : device->getAvailableSampleRates())
            rateBox.addItem (juce::String ((int) r) + " Hz", (int) r);
        for (int b : device->getAvailableBufferSizes())
            bufferBox.addItem (juce::String (b) + " samples", b);
        rateBox.setSelectedId ((int) device->getCurrentSampleRate(), juce::dontSendNotification);
        bufferBox.setSelectedId (device->getCurrentBufferSizeSamples(), juce::dontSendNotification);
    }

    void drawPreviewGraph (juce::Graphics& g, juce::Rectangle<float> box)
    {
        g.setColour (juce::Colour (0xff080a18));
        g.fillRoundedRectangle (box, 5.0f);
        g.setColour (blue.withAlpha (0.5f));
        g.drawRoundedRectangle (box, 5.0f, 1.0f);
        g.setColour (grey);
        g.setFont (juce::Font (juce::FontOptions (11.0f)));
        g.drawText ("VISTA PREVIA L/R (" + juce::String ((int) left.size()) + "/" + juce::String (numPoints) + ")",
                    box.withHeight (14.0f).toNearestInt(), juce::Justification::centred);
        if (! previewProfile.valid()) return;

        const auto plot = box.reduced (8.0f, 3.0f).withTrimmedTop (12.0f);
        auto draw = [&] (const std::vector<double>& v, juce::Colour col)
        {
            juce::Path p;
            for (size_t i = 0; i < previewProfile.freq.size(); ++i)
            {
                const float x = plot.getX() + plot.getWidth() * (float) (std::log (previewProfile.freq[i] / 20.0) / std::log (1000.0));
                const float y = plot.getCentreY() - (float) juce::jlimit (-12.0, 12.0, v[i]) / 24.0f * plot.getHeight();
                if (i == 0) p.startNewSubPath (x, y); else p.lineTo (x, y);
            }
            g.setColour (col);
            g.strokePath (p, juce::PathStrokeType (1.4f));
        };
        draw (previewProfile.left, purple);
        draw (previewProfile.right, blue);
    }

    void toggleTracking()
    {
        const int m = mode.load();
        if (m == sweeping || m == countdown)
        {
            trackButton.setToggleState (false, juce::dontSendNotification);
            return;
        }
        if (! trackButton.getToggleState())
        {
            mode = idle;
            micSignalOk = false;
            micInTargetZone = false;
            inZoneSince = 0.0;
            say ("Rastreador detenido.");
            return;
        }
        auto* device = devices.getCurrentAudioDevice();
        if (device == nullptr || device->getActiveInputChannels().isZero()
            || device->getActiveOutputChannels().countNumberOfSetBits() < 2)
        {
            trackButton.setToggleState (false, juce::dontSendNotification);
            say ("Activa una entrada y dos salidas en la configuracion de audio.");
            return;
        }

        noiseButton.setToggleState (false, juce::dontSendNotification);
        mode = idle;
        {
            const juce::ScopedLock sl (devices.getAudioCallbackLock());
            sampleRate = device->getCurrentSampleRate();
            trackChirp = cyber::makeTrackerChirp (sampleRate);
            trackWindow = (size_t) (sampleRate * 0.18); // 180 ms por canal
            trackWorkL.assign (trackWindow, 0.0f);
            trackWorkR.assign (trackWindow, 0.0f);
            trackReadyL.assign (trackWindow, 0.0f);
            trackReadyR.assign (trackWindow, 0.0f);
            trackPos = 0;
            trackReady = false;
            micIndex = micChannel.getSelectedId() - 1;
            mode = tracking;
        }
        micSignalOk = false;
        micInTargetZone = false;
        histL.clear();
        histR.clear();
        inZoneSince = 0.0;
        say (hasCenterRef
             ? "Rastreador activo: mueve el microfono hacia el punto azul iluminado."
             : "Rastreador activo: pon el microfono en el Punto 1 (Centro) y pulsa FIJAR CENTRO.");
    }

    static double median (const std::deque<double>& d)
    {
        std::vector<double> v (d.begin(), d.end());
        std::sort (v.begin(), v.end());
        return v[v.size() / 2];
    }

    void captureCenterReference()
    {
        if (mode.load() != tracking || ! micSignalOk || histL.size() < 3)
        {
            say ("Activa RASTREAR MICRO y espera 2 segundos antes de fijar el centro.");
            return;
        }
        refDelayL = median (histL);
        refDelayR = median (histR);
        hasCenterRef = true;
        micNormX = micNormY = shownX = shownY = 0.0f;
        say ("Centro fijado. Mueve el microfono despacio.");
    }

    void processTrackingFrame()
    {
        std::vector<float> bufL, bufR;
        {
            const juce::SpinLock::ScopedLockType sl (trackBufLock);
            bufL = trackReadyL;
            bufR = trackReadyR;
        }
        double snrL = 0.0, snrR = 0.0;
        const int early = (int) (sampleRate * 0.008);
        const double dL = cyber::findChirpDelaySamples (bufL, trackChirp, snrL, early);
        const double dR = cyber::findChirpDelaySamples (bufR, trackChirp, snrR, early);
        if (dL < 0.0 || dR < 0.0 || snrL < 4.5 || snrR < 4.5)
            return; // se conserva la ultima posicion valida (sin parpadeo)

        // Mediana de las ultimas 5 lecturas: descarta brincos por rebotes o ruido
        histL.push_back (dL);
        histR.push_back (dR);
        if (histL.size() > 5) { histL.pop_front(); histR.pop_front(); }
        lastFrameMs = juce::Time::getMillisecondCounterHiRes();
        if (histL.size() < 3) return;
        micSignalOk = true;

        const double mL = median (histL), mR = median (histR);
        liveDelayLRMs = (mR - mL) * 1000.0 / sampleRate;
        const double toCm = 34300.0 / sampleRate;
        if (hasCenterRef)
        {
            const double a = (mL - refDelayL) * toCm, b = (mR - refDelayR) * toCm;
            micNormX = (float) ((a - b) / 30.0);
            micNormY = (float) ((a + b) / (1.73205 * 30.0));
        }
        else
        {
            micNormX = (float) ((mL - mR) * toCm / 30.0);
            micNormY = 0.0f;
        }
    }

    // Se llama 30 veces por segundo: movimiento suave, zona objetivo y auto-medicion
    void updateTracking()
    {
        const double now = juce::Time::getMillisecondCounterHiRes();
        if (now - lastFrameMs > 2000.0)
        {
            micSignalOk = false;
            histL.clear();
            histR.clear();
        }
        shownX += 0.15f * (micNormX - shownX);
        shownY += 0.15f * (micNormY - shownY);

        const int done = (int) left.size();
        if (! micSignalOk || ! hasCenterRef || done >= numPoints)
        {
            micInTargetZone = false;
            inZoneSince = 0.0;
            return;
        }
        const float tx = spots[done].heightOnly ? 0.0f : spots[done].x;
        const float ty = spots[done].heightOnly ? 0.0f : spots[done].y;
        // Entra a 12 cm y no sale hasta 17 cm (el microfono es grande y el pulso se mueve)
        micInTargetZone = std::hypot (micNormX - tx, micNormY - ty) <= (micInTargetZone ? 0.57f : 0.40f);

        if (! micInTargetZone || ! autoMeasureButton.getToggleState() || spots[done].heightOnly)
        {
            inZoneSince = 0.0;
            return;
        }
        if (inZoneSince == 0.0) inZoneSince = now;
        else if (now - inZoneSince >= 1200.0)
        {
            inZoneSince = 0.0;
            startMeasurement();
        }
    }

    void startMeasurement()
    {
        const int m = mode.load();
        if (m == sweeping || m == countdown) return;
        auto* device = devices.getCurrentAudioDevice();
        if (device == nullptr || device->getActiveInputChannels().isZero()
            || device->getActiveOutputChannels().countNumberOfSetBits() < 2)
        {
            say ("Activa una entrada y dos salidas en la configuracion de audio.");
            return;
        }
        if ((int) left.size() >= numPoints) { say ("Ya estan los 9 puntos. Guarda el perfil."); return; }

        resumeTrackingAfterMeasure = trackButton.getToggleState();
        noiseButton.setToggleState (false, juce::dontSendNotification);
        mode = idle;
        {
            const juce::ScopedLock sl (devices.getAudioCallbackLock());
            sampleRate = device->getCurrentSampleRate();
            sweep = cyber::makeSweep (sampleRate, sweepSeconds, 0.25);
            lead = (size_t) (sampleRate * 0.5);
            segment = lead + sweep.size() + (size_t) (sampleRate * 1.5);
            record.assign (segment * 2, 0.0f);
            position = 0;
            clipped = false;
            micIndex = micChannel.getSelectedId() - 1;

            countdownTotalSamples = (size_t) (sampleRate * countdownSecs);
            countdownPos = 0;
            countdownDisplaySec = countdownSecs;
            mode = countdown;
        }
        say ("Cuenta regresiva de 5 segundos... suelta el mouse y quedate quieto (pulsa MEDIR PUNTO de nuevo para cancelar).");
    }

    void finishMeasurement()
    {
        mode = idle;
        const auto mid = record.begin() + (long) segment;
        const std::vector<float> recL (record.begin(), mid), recR (mid, record.end());
        float peakL = 0.0f, peakR = 0.0f;
        for (float v : recL) peakL = juce::jmax (peakL, std::abs (v));
        for (float v : recR) peakR = juce::jmax (peakR, std::abs (v));

        if (clipped) { say ("El microfono saturo. Baja la ganancia y repite este punto."); return; }
        if (juce::jmin (peakL, peakR) < 0.01f)
        {
            say ("Casi no llega senal. Revisa +48V, la entrada elegida y el volumen, y repite.");
            return;
        }
        const auto a = cyber::analyseSweep (recL, sweep, sampleRate);
        const auto b = cyber::analyseSweep (recR, sweep, sampleRate);
        if (juce::jmin (a.snrDb, b.snrDb) < 30.0)
        {
            say ("Ruido detectado (o senal muy baja). Repite este punto.");
            return;
        }
        left.push_back (a.power);
        right.push_back (b.power);

        const double delayMs = (double) ((long long) b.peakSample - (long long) a.peakSample) * 1000.0 / sampleRate;
        pointDelaysMs.push_back (delayMs);

        // Si acabamos de medir el Punto 1 con rastreador y no habia centro fijado, podemos usar el retardo medido
        updatePreviewProfile();

        if ((int) left.size() < numPoints)
        {
            say ("Punto " + juce::String ((int) left.size()) + " correcto (retardo L/R: "
                 + juce::String (delayMs, 2) + " ms). Mueve el microfono al siguiente punto.");
            if (resumeTrackingAfterMeasure)
            {
                trackButton.setToggleState (true, juce::dontSendNotification);
                toggleTracking();
            }
        }
        else
        {
            trackButton.setToggleState (false, juce::dontSendNotification);
            say ("Medicion completa (9/9). Revisa la vista previa y pulsa GUARDAR PERFIL.");
        }
    }

    cyber::Profile buildProfile() const
    {
        cyber::Profile p;
        if (left.empty()) return p;
        p.freq = cyber::makeGrid();
        for (size_t i = 0; i < p.freq.size(); ++i)
        {
            double l = 0.0, r = 0.0;
            for (size_t n = 0; n < left.size(); ++n) { l += left[n][i]; r += right[n][i]; }
            const double cal = cyber::interp (micFreq, micDb, p.freq[i]);
            p.left.push_back (10.0 * std::log10 (l / (double) left.size() + 1.0e-20) - cal);
            p.right.push_back (10.0 * std::log10 (r / (double) right.size() + 1.0e-20) - cal);
        }
        // Retardo L/R tomado del Punto 1 (posicion central de escucha)
        if (! pointDelaysMs.empty())
            p.delayLRMs = pointDelaysMs.front();
        cyber::normalise (p);
        return p;
    }

    void updatePreviewProfile()
    {
        previewProfile = buildProfile();
        repaint();
    }

    void saveProfile()
    {
        const int m = mode.load();
        if (m == sweeping || m == countdown) return;
        if ((int) left.size() < minPoints) { say ("Mide al menos 3 puntos (recomendado: 9)."); return; }
        const auto content = juce::String (cyber::writeProfile (buildProfile()));
        chooser = std::make_unique<juce::FileChooser> ("Guardar perfil",
            juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("Mis monitores.cybercal"),
            "*.cybercal");
        chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                                  | juce::FileBrowserComponent::warnAboutOverwriting,
            [this, content] (const juce::FileChooser& fc)
            {
                auto f = fc.getResult();
                if (f == juce::File()) return;
                f = f.withFileExtension ("cybercal");
                say (f.replaceWithText (content) ? "Guardado: " + f.getFullPathName() + ". Cargalo en el plugin."
                                                 : juce::String ("No se pudo guardar el archivo."));
            });
    }

    void loadMicCalibration()
    {
        chooser = std::make_unique<juce::FileChooser> ("Calibracion del microfono", juce::File(), "*.txt;*.cal;*.csv");
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [this] (const juce::FileChooser& fc)
            {
                const auto f = fc.getResult();
                if (! f.existsAsFile()) return;
                juce::StringArray lines;
                f.readLines (lines);
                std::vector<double> freqs, dbs;
                for (const auto& line : lines)
                {
                    if (! juce::CharacterFunctions::isDigit (line.trimStart()[0])) continue;
                    const auto v = cyber::numbersIn (line.toStdString());
                    if (v.size() >= 2 && (freqs.empty() || v[0] > freqs.back()))
                    {
                        freqs.push_back (v[0]);
                        dbs.push_back (v[1]);
                    }
                }
                if (freqs.size() < 8) { say ("Ese archivo no parece una calibracion de microfono."); return; }
                const double ref = cyber::interp (freqs, dbs, 1000.0);
                for (auto& d : dbs) d -= ref;
                micFreq = freqs;
                micDb = dbs;
                updatePreviewProfile();
                say ("Calibracion cargada: " + f.getFileName());
            });
    }

    void audioDeviceIOCallbackWithContext (const float* const* in, int numIn, float* const* out, int numOut,
                                           int numSamples, const juce::AudioIODeviceCallbackContext&) override
    {
        for (int c = 0; c < numOut; ++c)
            juce::FloatVectorOperations::clear (out[c], numSamples);

        const float* mic = numIn > 0 ? in[juce::jmin (micIndex.load(), numIn - 1)] : nullptr;
        float peak = 0.0f;
        const int m = mode.load();

        for (int i = 0; i < numSamples; ++i)
        {
            const float x = mic != nullptr ? mic[i] : 0.0f;
            peak = juce::jmax (peak, std::abs (x));

            if (m == noise && numOut >= 2)
            {
                const float white1 = random.nextFloat() * 2.0f - 1.0f;
                b0 = 0.99765f * b0 + white1 * 0.0990460f;
                b1 = 0.96300f * b1 + white1 * 0.2965164f;
                b2 = 0.57000f * b2 + white1 * 1.0526913f;
                out[0][i] = out[1][i] = (b0 + b1 + b2 + white1 * 0.1848f) * 0.04f;
            }
            else if (m == tracking && numOut >= 2 && trackWindow > 0)
            {
                const size_t totalWin = trackWindow * 2;
                const size_t ch = trackPos < trackWindow ? 0 : 1;
                const size_t t = trackPos % trackWindow;
                if (t < trackChirp.size())
                    out[ch][i] = juce::jlimit (-0.9f, 0.9f, trackChirp[t] * clickGain.load());
                if (ch == 0) trackWorkL[t] = x;
                else         trackWorkR[t] = x;

                if (++trackPos >= totalWin)
                {
                    trackPos = 0;
                    const juce::SpinLock::ScopedTryLockType tl (trackBufLock);
                    if (tl.isLocked())
                    {
                        std::copy (trackWorkL.begin(), trackWorkL.end(), trackReadyL.begin());
                        std::copy (trackWorkR.begin(), trackWorkR.end(), trackReadyR.begin());
                        trackReady = true;
                    }
                }
            }
            else if (m == countdown && numOut >= 2)
            {
                const size_t srInt = (size_t) juce::jmax (1.0, sampleRate);
                const size_t secIdx = countdownPos / srInt;
                const size_t inSec = countdownPos % srInt;
                const int secLeft = juce::jmax (1, countdownSecs - (int) secIdx);
                countdownDisplaySec = secLeft;

                // Pitido suave de 75 ms al inicio de cada segundo
                const size_t beepLen = (size_t) (sampleRate * 0.075);
                if (inSec < beepLen)
                {
                    const double freq = (secLeft == 1) ? 1320.0 : 880.0;
                    const double env = std::sin (cyber::pi * (double) inSec / (double) beepLen);
                    const float s = (float) (std::sin (2.0 * cyber::pi * freq * (double) inSec / sampleRate) * env * 0.08);
                    out[0][i] = out[1][i] = s;
                }

                if (++countdownPos >= countdownTotalSamples)
                {
                    position = 0;
                    mode = sweeping;
                }
            }
            else if (m == sweeping && position < record.size() && numOut >= 2)
            {
                const size_t channel = position / segment, t = position % segment;
                if (t >= lead && t - lead < sweep.size())
                    out[channel][i] = sweep[t - lead];
                record[position++] = x;
                if (std::abs (x) > 0.98f) clipped = true;
                if (position == record.size()) mode = finished;
            }
        }
        level = juce::jmax (peak, level.load() * 0.92f);
    }

    void audioDeviceAboutToStart (juce::AudioIODevice*) override {}
    void audioDeviceStopped() override
    {
        int expected = sweeping;
        mode.compare_exchange_strong (expected, aborted);
        expected = countdown;
        mode.compare_exchange_strong (expected, idle);
        expected = tracking;
        mode.compare_exchange_strong (expected, idle);
    }

    void timerCallback() override
    {
        const int m = mode.load();
        if (m == tracking && trackReady.exchange (false))
            processTrackingFrame();
        if (mode.load() == tracking)
            updateTracking();
        else
            micInTargetZone = false;
        if (mode.load() != tracking && trackButton.getToggleState() && m == idle)
            trackButton.setToggleState (false, juce::dontSendNotification);
        if (m == sweeping && ! sweepingNoticeShown)
        {
            sweepingNoticeShown = true;
            say ("Midiendo... no te muevas ni hagas ruido. Suena primero el izquierdo y luego el derecho.");
        }
        else if (m != sweeping)
        {
            sweepingNoticeShown = false;
        }
        if (m == finished) finishMeasurement();
        if (m == aborted) { mode = idle; say ("Cambio el dispositivo de audio. Repite el punto."); }
        repaint();
    }

    juce::AudioDeviceManager devices;
    CyberStyle style;
    juce::ComboBox typeBox, outBox, inBox, rateBox, bufferBox, micChannel;
    juce::TextButton testButton { "Test" };
    juce::Slider clickVolume;
    std::atomic<float> clickGain { 1.0f };
    std::deque<double> histL, histR;
    double lastFrameMs = 0.0, inZoneSince = 0.0;
    float shownX = 0.0f, shownY = 0.0f;
    juce::TextButton trackButton { "RASTREAR MICRO" }, setCenterButton { "FIJAR CENTRO" }, autoMeasureButton { "AUTO-MEDIR" };
    juce::TextButton noiseButton { "PROBAR NIVEL" }, calButton { "CAL. MICROFONO" }, measureButton { "MEDIR PUNTO" },
                     undoButton { "BORRAR ULTIMO" }, saveButton { "GUARDAR PERFIL" }, resetButton { "REINICIAR" };
    std::unique_ptr<juce::FileChooser> chooser;
    juce::String status;

    std::atomic<int> mode { idle }, micIndex { 0 }, countdownDisplaySec { countdownSecs };
    std::atomic<float> level { 0.0f };
    std::atomic<bool> clipped { false }, trackReady { false };
    std::vector<float> sweep, record;
    size_t position = 0, segment = 1, lead = 0;
    size_t countdownTotalSamples = 0, countdownPos = 0;
    double sampleRate = 48000.0;
    juce::Random random;
    float b0 = 0.0f, b1 = 0.0f, b2 = 0.0f;
    bool sweepingNoticeShown = false;
    bool resumeTrackingAfterMeasure = false;

    // Estado del rastreador acustico
    std::vector<float> trackChirp, trackWorkL, trackWorkR, trackReadyL, trackReadyR;
    juce::SpinLock trackBufLock;
    size_t trackWindow = 0, trackPos = 0;
    bool micSignalOk = false, hasCenterRef = false, micInTargetZone = false;
    double refDelayL = 0.0, refDelayR = 0.0, liveDelayLRMs = 0.0;
    float micNormX = 0.0f, micNormY = 0.0f;

    std::vector<std::vector<double>> left, right;
    std::vector<double> pointDelaysMs;
    std::vector<double> micFreq, micDb;
    cyber::Profile previewProfile;
};

class MeasureApplication : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override { return "Cyber Room Pro Measure"; }
    const juce::String getApplicationVersion() override { return "1.2.0"; }
    void initialise (const juce::String&) override
    {
        // En pantallas pequenas (o con escala de Windows al 150%) se reduce toda la ventana
        if (auto* screen = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())
            juce::Desktop::getInstance().setGlobalScaleFactor (juce::jmin (1.0f,
                (float) screen->userArea.getWidth() / 1360.0f, (float) screen->userArea.getHeight() / 764.0f));
        window = std::make_unique<Window>();
    }
    void shutdown() override { window = nullptr; }

private:
    struct Window : public juce::DocumentWindow
    {
        Window() : DocumentWindow ("Cyber Room Pro Measure 1.2", juce::Colour (0xff121119), DocumentWindow::closeButton
                                                                                    | DocumentWindow::minimiseButton)
        {
            setUsingNativeTitleBar (true);
            setContentOwned (new MeasureComponent(), true);
            centreWithSize (getWidth(), getHeight());
            setVisible (true);
        }
        void closeButtonPressed() override { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }
    };
    std::unique_ptr<Window> window;
};

START_JUCE_APPLICATION (MeasureApplication)
