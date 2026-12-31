#include <JuceHeader.h>
#include <BinaryData.h>
using APVTS = juce::AudioProcessorValueTreeState;

class Plugin : public juce::AudioProcessor {
public:
    APVTS params { *this, nullptr, "P", layout() };
    Plugin() : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                                .withOutput ("Out", juce::AudioChannelSet::stereo())) {}
    static APVTS::ParameterLayout layout() {
        using F = juce::AudioParameterFloat; using C = juce::AudioParameterChoice; using B = juce::AudioParameterBool;
        APVTS::ParameterLayout l;
        l.add (std::make_unique<F> (juce::ParameterID { "speed", 1 }, "Retune Speed", 0.0f, 100.0f, 50.0f),
               std::make_unique<F> (juce::ParameterID { "amount", 1 }, "Correction", 0.0f, 100.0f, 100.0f),
               std::make_unique<F> (juce::ParameterID { "mix", 1 }, "Mix", 0.0f, 1.0f, 1.0f),
               std::make_unique<C> (juce::ParameterID { "key", 1 }, "Key",
                   juce::StringArray { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" }, 0),
               std::make_unique<C> (juce::ParameterID { "scale", 1 }, "Scale",
                   juce::StringArray { "Mayor", "Menor", "Cromatica" }, 0),
               std::make_unique<B> (juce::ParameterID { "bypass", 1 }, "Bypass", false));
        return l;
    }
    float get (const char* id) const { return params.getRawParameterValue (id)->load(); }

    void prepareToPlay (double rate, int) override {
        sr = rate; history.fill (0); pos = count = 0; phase = 0; ratio = target = 1;
        for (auto& d : delay) d.fill (0);
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& l) const override {
        auto out = l.getMainOutputChannelSet();
        return out == l.getMainInputChannelSet()
            && (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo());
    }

    void processBlock (juce::AudioBuffer<float>& buf, juce::MidiBuffer&) override {
        juce::ScopedNoDenormals noDenormals;
        if (get ("bypass") > 0.5f) return;
        const int chans = juce::jmin (2, buf.getNumChannels());
        const float window = (float) (0.03 * sr), mix = get ("mix");
        const float ms = 1.0f + (100.0f - get ("speed")) * 2.0f;
        const float smooth = 1.0f - std::exp (-1.0f / (float) (0.001 * ms * sr));
        for (int n = 0; n < buf.getNumSamples(); ++n) {
            history[(size_t) (count % N)] = buf.getSample (0, n);
            if (++count % 512 == 0) analyse();
            ratio += smooth * (target - ratio);
            phase += (1.0f - ratio) / window;
            phase -= std::floor (phase);
            for (int c = 0; c < chans; ++c) {
                const float dry = buf.getSample (c, n);
                delay[c][(size_t) pos] = dry;
                float wet = 0;
                for (int tap = 0; tap < 2; ++tap) {
                    float p = std::fmod (phase + 0.5f * tap, 1.0f);
                    float r = (float) pos - p * window;
                    if (r < 0) r += D;
                    int i = (int) r; float f = r - i;
                    float s = delay[c][(size_t) (i % D)] * (1 - f) + delay[c][(size_t) ((i + 1) % D)] * f;
                    float g = std::sin (juce::MathConstants<float>::pi * p);
                    wet += s * g * g;
                }
                buf.setSample (c, n, dry + mix * (wet - dry));
            }
            pos = (pos + 1) % D;
        }
    }

    // Deteccion de tono (YIN) y ajuste a la nota mas cercana de la escala
    void analyse() {
        const int W = 1024, minLag = (int) (sr / 1000), maxLag = juce::jmin ((int) (sr / 70), N - W - 1);
        double sum = 0; int best = 0; float bestVal = 0.15f;
        auto at = [this] (int back) { return history[(size_t) (((count - 1 - back) % N + N) % N)]; };
        for (int lag = 1; lag <= maxLag; ++lag) {
            double d = 0;
            for (int i = 0; i < W; ++i) { float x = at (i) - at (i + lag); d += x * x; }
            sum += d;
            float v = sum > 0 ? (float) (d * lag / sum) : 1.0f;
            if (lag >= minLag && v < bestVal) { best = lag; bestVal = v; }
            else if (best > 0 && v > bestVal) break;
        }
        if (best == 0) { target = 1; return; }
        const float midi = 69.0f + 12.0f * std::log2 ((float) sr / best / 440.0f);
        const int key = (int) get ("key"), scale = (int) get ("scale");
        const int masks[] = { 0xAB5, 0x5AD, 0xFFF };
        float note = midi, dist = 100;
        for (int m = (int) midi - 2; m <= (int) midi + 3; ++m)
            if (((masks[scale] >> ((m - key + 120) % 12)) & 1) && std::abs (m - midi) < dist) {
                dist = std::abs (m - midi); note = (float) m;
            }
        target = std::pow (2.0f, (note - midi) * get ("amount") / 1200.0f);
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "VST Autotunes"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.05; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock& m) override {
        if (auto x = params.copyState().createXml()) copyXmlToBinary (*x, m);
    }
    void setStateInformation (const void* data, int size) override {
        if (auto x = getXmlFromBinary (data, size)) params.replaceState (juce::ValueTree::fromXml (*x));
    }
private:
    static constexpr int N = 4096, D = 8192;
    std::array<float, N> history {};
    std::array<float, D> delay[2] {};
    double sr = 44100; int pos = 0; long long count = 0;
    float phase = 0, ratio = 1, target = 1;
};

// Zona invisible sobre la imagen
struct Zone : juce::Button {
    std::function<bool()> active;
    Zone() : juce::Button ({}) {}
    void paintButton (juce::Graphics& g, bool over, bool) override {
        const bool on = active && active();
        if (! on && ! over) return;
        g.setColour (juce::Colours::lime.withAlpha (on ? 0.9f : 0.35f));
        g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (1), 5, 2);
    }
};

class Editor : public juce::AudioProcessorEditor, private juce::Timer {
public:
    explicit Editor (Plugin& pl) : AudioProcessorEditor (pl), p (pl) {
        image = juce::ImageCache::getFromMemory (BinaryData::fondo_png, BinaryData::fondo_pngSize);
        knob (speed, "speed", "Speed "); knob (amount, "amount", "Correction ");
        for (auto* z : { &keyA, &keyC }) click (*z, [this] { set ("key", (float) (((int) p.get ("key") + 1) % 12)); });
        for (auto* z : { &scaleA, &scaleC }) click (*z, [this] { set ("scale", (float) (((int) p.get ("scale") + 1) % 3)); });
        click (dry, [this] { set ("mix", 0.0f); });
        click (wet, [this] { set ("mix", 1.0f); });
        click (half, [this] { set ("mix", 0.5f); });
        for (auto* z : { &bypass, &power }) click (*z, [this] { set ("bypass", p.get ("bypass") > 0.5f ? 0.0f : 1.0f); });
        bypass.active = [this] { return p.get ("bypass") > 0.5f; };
        addAndMakeVisible (info);
        info.setJustificationType (juce::Justification::centred);
        info.setColour (juce::Label::textColourId, juce::Colours::lime);
        setSize (1288, 725);
        startTimerHz (15);
    }
    void paint (juce::Graphics& g) override { g.drawImage (image, getLocalBounds().toFloat()); }
    void resized() override {
        // coordenadas medidas sobre la imagen de 2576 x 1449
        auto put = [this] (juce::Component& c, int x, int y, int w, int h) { c.setBounds (x / 2, y / 2, w / 2, h / 2); };
        put (speed, 115, 235, 145, 145); put (amount, 325, 235, 145, 145);
        put (keyA, 105, 695, 170, 68);   put (scaleA, 308, 695, 178, 68);
        put (keyC, 105, 885, 82, 60);    put (scaleC, 205, 885, 127, 60);
        put (dry, 2095, 885, 110, 58);   put (wet, 2228, 885, 108, 58);  put (half, 2360, 885, 110, 58);
        put (bypass, 118, 1258, 256, 76); put (power, 1908, 1258, 96, 96);
        put (info, 700, 1195, 600, 50);
    }
private:
    void set (const char* id, float v) {
        auto* prm = p.params.getParameter (id);
        prm->beginChangeGesture(); prm->setValueNotifyingHost (prm->convertTo0to1 (v)); prm->endChangeGesture();
    }
    void click (Zone& z, std::function<void()> f) { addAndMakeVisible (z); z.onClick = std::move (f); }
    void knob (juce::Slider& s, const char* id, const juce::String& name) {
        addAndMakeVisible (s);
        s.setSliderStyle (juce::Slider::RotaryVerticalDrag);
        s.setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
        s.setAlpha (0.0f);
        attachments.push_back (std::make_unique<APVTS::SliderAttachment> (p.params, id, s));
        s.onValueChange = [this, &s, name] { info.setText (name + juce::String ((int) s.getValue()), juce::dontSendNotification); };
    }
    void timerCallback() override {
        const char* keys[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        const char* scales[] = { "Mayor", "Menor", "Cromatica" };
        if (! speed.isMouseButtonDown() && ! amount.isMouseButtonDown())
            info.setText (juce::String (keys[(int) p.get ("key")]) + " " + scales[(int) p.get ("scale")]
                          + "  |  Mix " + juce::String ((int) (p.get ("mix") * 100)) + "%", juce::dontSendNotification);
        bypass.repaint();
    }
    Plugin& p; juce::Image image; juce::Label info;
    juce::Slider speed, amount;
    Zone keyA, keyC, scaleA, scaleC, dry, wet, half, bypass, power;
    std::vector<std::unique_ptr<APVTS::SliderAttachment>> attachments;
};

juce::AudioProcessorEditor* Plugin::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Plugin(); }
