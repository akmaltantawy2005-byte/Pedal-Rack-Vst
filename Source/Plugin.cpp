#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
#include "Circuits.h"
using namespace juce;
using APVTS = AudioProcessorValueTreeState;

// Parameter order must match the preset table below.
static const char* ids[] = {
 "cOn","cSus", "wOn","wPos","wAuto", "dOn","dType","dGain","dTone","dLvl",
 "aGain","aBass","aMid","aTre","aVol", "mOn","mType","mRate","mDep","mMix",
 "tOn","tTime","tFb","tMix", "rOn","rSize","rMix" };
struct Preset { const char* name; float v[27]; };
static const Preset presets[] = {
 {"Gary Moore",   {1,.3f, 0,.5f,0, 1,1,.75f,.6f,.6f,  .55f,0,3,1,.5f,   0,0,.5f,.3f,.3f, 1,380,.3f,.22f, 1,.6f,.25f}},
 {"David Gilmour",{1,.7f, 0,.5f,0, 1,2,.6f,.45f,.55f, .2f,2,-1,1,.55f,  1,1,.2f,.6f,.35f, 1,440,.42f,.35f, 1,.7f,.25f}},
 {"Santana",      {1,.3f, 0,.55f,0, 1,0,.55f,.45f,.65f, .65f,0,5,-2,.5f, 0,0,.5f,.3f,.2f, 1,370,.28f,.2f, 1,.5f,.2f}},
 {"Steve Vai",    {1,.4f, 0,.5f,.6f, 1,3,.7f,.6f,.55f, .5f,1,1,2,.5f,    1,0,.8f,.3f,.3f, 1,500,.35f,.28f, 1,.55f,.22f}},
 {"Slash",        {0,.3f, 0,.6f,0, 0,0,.4f,.5f,.6f,   .75f,1,3,1,.5f,    0,0,.5f,.3f,.2f, 1,320,.2f,.14f, 1,.4f,.15f}} };

static APVTS::ParameterLayout layout()
{
    APVTS::ParameterLayout l;
    for (int i = 0; i < 27; ++i) {
        String id = ids[i];
        if (id.endsWith("On")) l.add(std::make_unique<AudioParameterBool>(ParameterID{id,1}, id, presets[0].v[i] > 0.5f));
        else if (id.endsWith("Type")) l.add(std::make_unique<AudioParameterChoice>(ParameterID{id,1}, id,
                 id == "dType" ? StringArray{"Screamer","Governor","Big Fuzz","Distortion"} : StringArray{"Chorus","Flanger","Uni-Vibe"}, (int) presets[0].v[i]));
        else {
            NormalisableRange<float> r(0.f, 1.f);
            if (id == "aBass" || id == "aMid" || id == "aTre") r = {-12.f, 12.f};
            if (id == "tTime") r = {40.f, 1000.f};
            if (id == "tFb") r = {0.f, .85f};
            l.add(std::make_unique<AudioParameterFloat>(ParameterID{id,1}, id, r, presets[0].v[i]));
        }
    }
    auto fl = [&](String id, float lo, float hi, float def) { l.add(std::make_unique<AudioParameterFloat>(ParameterID{id,1}, id, NormalisableRange<float>(lo, hi), def)); };
    l.add(std::make_unique<AudioParameterBool>(ParameterID{"hOn",1}, "Whammy", false));
    fl("hSemi", -12, 12, 12); fl("hMix", 0, 1, 1);
    l.add(std::make_unique<AudioParameterBool>(ParameterID{"gOn",1}, "Graphic EQ", false));
    for (int i = 0; i < 10; ++i) fl("g" + String(i), -12, 12, 0);
    return l;
}

class Rack : public AudioProcessor
{
public:
    APVTS s { *this, nullptr, "state", layout() };
    Rack() : AudioProcessor(BusesProperties().withInput("In", AudioChannelSet::stereo()).withOutput("Out", AudioChannelSet::stereo())) {}

    void loadPreset(int n) {
        current = n;
        for (int i = 0; i < 27; ++i) { auto* p = s.getParameter(ids[i]); p->setValueNotifyingHost(p->convertTo0to1(presets[n].v[i])); }
        static const float slashEq[10] { -3,0,2,3,3,4,4,2,0,-2 };
        auto set = [this](String id, float v) { auto* p = s.getParameter(id); p->setValueNotifyingHost(p->convertTo0to1(v)); };
        set("hOn", 0); set("gOn", n == 4 ? 1.f : 0.f);
        for (int i = 0; i < 10; ++i) set("g" + String(i), n == 4 ? slashEq[i] : 0.f);
    }
    bool isBusesLayoutSupported(const BusesLayout& b) const override {
        auto in = b.getMainInputChannelSet(), out = b.getMainOutputChannelSet();
        return (in == AudioChannelSet::mono() || in == AudioChannelSet::stereo())
            && (out == AudioChannelSet::stereo() || out == in);
    }
    void prepareToPlay(double rate, int block) override {
        sr = rate;
        dsp::ProcessSpec spec { rate, (uint32) block, (uint32) getTotalNumOutputChannels() };
        for (auto* f : { &pre, &mid, &tone, &scoop, &bass, &amid, &treble, &cabHp, &cabPk, &cabLp1, &cabLp2 }) f->prepare(spec);
        comp.prepare(spec); wah.prepare(spec); mod.prepare(spec); verb.prepare(spec);
        wah.setType(dsp::StateVariableTPTFilterType::bandpass); wah.setResonance(4.f);
        delay.setMaximumDelayInSamples((int) (rate * 1.1) + 1); delay.prepare(spec);
        for (auto* o : { &os1, &os2 }) { o->setUsingIntegerLatency(true); o->initProcessing((size_t) block); o->reset(); }
        setLatencySamples(roundToInt(os1.getLatencyInSamples() + os2.getLatencyInSamples()));
        for (auto& d : drives) d.reset((float) rate * 4);
        for (auto& g : geq) g.prepare(spec);
        conv.prepare(spec); shifter.setMaximumDelayInSamples((int) rate / 10); shifter.prepare(spec);
        env = 0; phase = vibe = 0; smoothTime = *s.getRawParameterValue("tTime");
    }
    void releaseResources() override {}

    void processBlock(AudioBuffer<float>& buf, MidiBuffer&) override {
        ScopedNoDenormals nd;
        auto get = [this](const char* id) { return s.getRawParameterValue(id)->load(); };
        const int n = buf.getNumSamples(), ch = buf.getNumChannels();
        if (getTotalNumInputChannels() == 1 && ch > 1) buf.copyFrom(1, 0, buf, 0, 0, n);
        dsp::AudioBlock<float> block(buf);
        dsp::ProcessContextReplacing<float> ctx(block);
        using C = dsp::IIR::ArrayCoefficients<float>;
        auto run = [&](Filter& f, std::array<float, 6> c) { *f.state = c; f.process(ctx); };

        if (get("cOn") > .5f) {
            const float k = get("cSus");
            comp.setThreshold(-12.f - 28.f * k); comp.setRatio(4.f); comp.setAttack(8.f); comp.setRelease(180.f);
            comp.process(ctx); block.multiplyBy(Decibels::decibelsToGain(12.f * k));
        }
        if (get("hOn") > .5f) {
            const float step = (1.f - std::pow(2.f, get("hSemi") / 12.f)) / (float) (sr * .04), mix = get("hMix");
            for (int i = 0; i < n; ++i) {
                phase += step; phase -= std::floor(phase);
                for (int c = 0; c < ch; ++c) {
                    const float x = buf.getSample(c, i); shifter.pushSample(c, x); float w = 0;
                    for (int h = 0; h < 2; ++h) {
                        const float q = std::fmod(phase + .5f * h, 1.f);
                        w += std::pow(std::sin(MathConstants<float>::pi * q), 2.f) * shifter.popSample(c, 1 + q * (float) (sr * .04), h == 1);
                    }
                    buf.setSample(c, i, x + mix * (w - x));
                }
            }
        }
        if (get("wOn") > .5f) {
            const float pos = get("wPos"), au = get("wAuto");
            for (int i = 0; i < n; ++i) {
                env += (std::abs(buf.getSample(0, i)) - env) * 0.002f;
                wah.setCutoffFrequency(400.f * std::pow(5.5f, jlimit(0.f, 1.f, pos + au * env * 5.f)));
                for (int c = 0; c < ch; ++c) buf.setSample(c, i, 1.4f * wah.processSample(c, buf.getSample(c, i)));
            }
        }
        if (get("dOn") > .5f) {
            const int type = (int) get("dType");
            const float g = get("dGain"), t = get("dTone"), lvl = get("dLvl");
            auto up = os1.processSamplesUp(block);
            for (size_t c = 0; c < up.getNumChannels(); ++c) {
                auto* d = up.getChannelPointer(c); auto& m = drives[c];
                for (size_t i = 0; i < up.getNumSamples(); ++i)
                    d[i] = type == 0 ? .8f * m.screamer(d[i], g, t) : type == 1 ? .5f * m.governor(d[i], g, t)
                         : type == 2 ? .8f * m.muff(d[i], g, t) : 1.6f * m.ds1(d[i], g, t);
            }
            os1.processSamplesDown(block);
            block.multiplyBy(lvl);
        }
        // Amp: preamp, tone stack, cabinet
        const float ag = 1.f + 30.f * get("aGain") * get("aGain");
        shape(os2, block, [ag](float x) { return std::tanh(x * ag + .15f) - std::tanh(.15f); });
        run(bass, C::makeLowShelf(sr, 150.f, .7f, Decibels::decibelsToGain(get("aBass"))));
        run(amid, C::makePeakFilter(sr, 750.f, .7f, Decibels::decibelsToGain(get("aMid"))));
        run(treble, C::makeHighShelf(sr, 2500.f, .7f, Decibels::decibelsToGain(get("aTre"))));
        if (get("gOn") > .5f)
            for (int i = 0; i < 10; ++i)
                run(geq[i], C::makePeakFilter(sr, jmin(31.25f * (float) (1 << i), (float) sr * .45f), 1.4f, Decibels::decibelsToGain(get(("g" + String(i)).toRawUTF8()))));
        if (irLoaded) conv.process(ctx); else {
        run(cabHp, C::makeHighPass(sr, 85.f));
        run(cabPk, C::makePeakFilter(sr, 2400.f, 1.f, 1.6f));
        run(cabLp1, C::makeLowPass(sr, 5000.f, .8f));
        run(cabLp2, C::makeLowPass(sr, 5500.f));
        }
        block.multiplyBy(get("aVol") * .8f);

        if (get("mOn") > .5f && get("mType") > 1.5f) {
            const float caps[4] { 15e-9f, 220e-9f, 470e-12f, 4.7e-9f };
            const float rate = .5f + get("mRate") * 7.f, dep = get("mDep"), mix = get("mMix");
            for (int i = 0; i < n; ++i) {
                vibe += rate / (float) sr; vibe -= std::floor(vibe);
                // lamp + LDR: resistance swings unevenly
                const float light = .5f + .5f * std::sin(MathConstants<float>::twoPi * vibe);
                const float R = 100e3f * std::pow(.08f, dep * light * light);
                for (int c = 0; c < ch; ++c) {
                    float x = buf.getSample(c, i), w = x;
                    for (int k = 0; k < 4; ++k) {
                        const float f = jmin(1.f / (MathConstants<float>::twoPi * R * caps[k]), (float) sr * .45f);
                        const float g = std::tan(MathConstants<float>::pi * f / (float) sr), a = (g - 1) / (g + 1);
                        const float o = a * w + ap[c][k]; ap[c][k] = w - a * o; w = o;
                    }
                    buf.setSample(c, i, x + mix * (w - x) );
                }
            }
        }
        else if (get("mOn") > .5f) {
            const bool fl = get("mType") > .5f;
            mod.setRate(.05f + get("mRate") * (fl ? 2.f : 5.f)); mod.setDepth(get("mDep") * (fl ? .8f : .4f));
            mod.setCentreDelay(fl ? 2.f : 9.f); mod.setFeedback(fl ? .6f : 0.f); mod.setMix(get("mMix"));
            mod.process(ctx);
        }
        if (get("tOn") > .5f) {
            const float time = get("tTime"), fb = get("tFb"), mix = get("tMix");
            for (int i = 0; i < n; ++i) {
                smoothTime += (time - smoothTime) * .0005f;
                for (int c = 0; c < ch; ++c) {
                    const float x = buf.getSample(c, i), d = delay.popSample(c, smoothTime * .001f * (float) sr);
                    lp[c] += (d - lp[c]) * .45f; // darker repeats, like tape/analog
                    delay.pushSample(c, x + lp[c] * fb);
                    buf.setSample(c, i, x + d * mix);
                }
            }
        }
        if (get("rOn") > .5f) {
            dsp::Reverb::Parameters p; p.roomSize = get("rSize"); p.wetLevel = get("rMix") * .6f; p.dryLevel = .7f;
            verb.setParameters(p); verb.process(ctx);
        }
    }

    AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const String getName() const override { return "Pedal Rack"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 5.0; }
    int getNumPrograms() override { return 5; }
    int getCurrentProgram() override { return current; }
    void setCurrentProgram(int n) override { if (n != current) loadPreset(n); }
    const String getProgramName(int n) override { return presets[n].name; }
    void changeProgramName(int, const String&) override {}
    void getStateInformation(MemoryBlock& d) override { if (auto x = s.copyState().createXml()) copyXmlToBinary(*x, d); }
    void setStateInformation(const void* d, int size) override {
        if (auto x = getXmlFromBinary(d, size)) { s.replaceState(ValueTree::fromXml(*x)); loadIR(File(s.state["ir"].toString())); }
    }
    int current = 0;
    void loadIR(const File& f) {
        if (! f.existsAsFile()) return;
        conv.loadImpulseResponse(f, dsp::Convolution::Stereo::yes, dsp::Convolution::Trim::yes, 0);
        irLoaded = true; s.state.setProperty("ir", f.getFullPathName(), nullptr);
    }
private:
    using Filter = dsp::ProcessorDuplicator<dsp::IIR::Filter<float>, dsp::IIR::Coefficients<float>>;
    template <typename F> static void shape(dsp::Oversampling<float>& os, dsp::AudioBlock<float>& b, F f) {
        auto up = os.processSamplesUp(b);
        for (size_t c = 0; c < up.getNumChannels(); ++c)
            for (size_t i = 0; i < up.getNumSamples(); ++i) up.getChannelPointer(c)[i] = f(up.getChannelPointer(c)[i]);
        os.processSamplesDown(b);
    }
    Drive drives[2];
    Filter geq[10];
    dsp::Convolution conv;
    std::atomic<bool> irLoaded { false };
    dsp::DelayLine<float, dsp::DelayLineInterpolationTypes::Linear> shifter;
    float phase = 0, vibe = 0, ap[2][4] {};
    double sr = 44100;
    float env = 0, smoothTime = 400, lp[2] {};
    Filter pre, mid, tone, scoop, bass, amid, treble, cabHp, cabPk, cabLp1, cabLp2;
    dsp::Compressor<float> comp;
    dsp::StateVariableTPTFilter<float> wah;
    dsp::Chorus<float> mod;
    dsp::Reverb verb;
    dsp::DelayLine<float, dsp::DelayLineInterpolationTypes::Linear> delay;
    // os channel count matches the output bus (mono or stereo)
    dsp::Oversampling<float> os1 { 2, 2, dsp::Oversampling<float>::filterHalfBandPolyphaseIIR },
                             os2 { 2, 2, dsp::Oversampling<float>::filterHalfBandPolyphaseIIR };
};

struct Stomp : LookAndFeel_V4 {
    void drawToggleButton(Graphics& g, ToggleButton& b, bool, bool down) override {
        auto r = b.getLocalBounds().toFloat();
        g.setColour(b.getToggleState() ? Colours::red : Colour(0xff401010)); g.fillEllipse(4, r.getCentreY() - 6, 12, 12);
        auto k = r.removeFromRight(r.getHeight()).reduced(down ? 4.f : 2.f);
        g.setGradientFill(ColourGradient(Colours::white, k.getX(), k.getY(), Colours::darkgrey, k.getRight(), k.getBottom(), false));
        g.fillEllipse(k); g.setColour(Colours::black); g.drawEllipse(k.reduced(5), 1.5f);
    }
    void drawRotarySlider(Graphics& g, int x, int y, int w, int h, float pos, float a0, float a1, Slider&) override {
        auto r = Rectangle<int>(x, y, w, h).toFloat().withSizeKeepingCentre(44, 44);
        g.setColour(Colour(0xff111111)); g.fillEllipse(r);
        g.setColour(Colours::silver); g.drawEllipse(r.reduced(2), 2);
        Path p; p.addRectangle(-2, -21, 4, 13);
        g.setColour(Colours::white); g.fillPath(p, AffineTransform::rotation(a0 + pos * (a1 - a0)).translated(r.getCentre()));
    }
};
struct Pedal : Component {
    String title; Colour colour;
    OwnedArray<Slider> knobs; OwnedArray<Label> names; std::unique_ptr<ToggleButton> sw; std::unique_ptr<ComboBox> type;
    OwnedArray<APVTS::SliderAttachment> sa; std::unique_ptr<APVTS::ButtonAttachment> ba; std::unique_ptr<APVTS::ComboBoxAttachment> ca;
    Pedal(APVTS& s, String t, Colour c, const char* on, const char* typeId, std::initializer_list<std::pair<const char*, const char*>> list) : title(t), colour(c) {
        for (auto& [id, name] : list) {
            auto* k = knobs.add(new Slider(Slider::RotaryHorizontalVerticalDrag, Slider::NoTextBox));
            auto* l = names.add(new Label({}, name)); l->setJustificationType(Justification::centred);
            k->setPopupDisplayEnabled(true, false, nullptr); addAndMakeVisible(k); addAndMakeVisible(l);
            sa.add(new APVTS::SliderAttachment(s, id, *k));
        }
        if (on) { sw = std::make_unique<ToggleButton>(); addAndMakeVisible(*sw); ba = std::make_unique<APVTS::ButtonAttachment>(s, on, *sw); }
        if (typeId) {
            type = std::make_unique<ComboBox>(); addAndMakeVisible(*type);
            type->addItemList(dynamic_cast<AudioParameterChoice*>(s.getParameter(typeId))->choices, 1);
            ca = std::make_unique<APVTS::ComboBoxAttachment>(s, typeId, *type);
        }
    }
    void paint(Graphics& g) override {
        g.setColour(colour); g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(4), 10);
        g.setColour(Colours::silver);
        for (float px : { 10.f, getWidth() - 17.f }) for (float py : { 10.f, getHeight() - 17.f }) g.fillEllipse(px, py, 7, 7);
        g.setColour(Colours::white); g.setFont(18.f); g.drawText(title, 0, 10, getWidth(), 22, Justification::centred);
    }
    void resized() override {
        if (type) type->setBounds(30, 38, getWidth() - 60, 22);
        for (int i = 0; i < knobs.size(); ++i) {
            const int cols = knobs.size() > 3 ? 3 : knobs.size(), w = (getWidth() - 16) / cols;
            const int x = 8 + (i % cols) * w, y = 64 + (i / cols) * 68;
            knobs[i]->setBounds(x, y, w, 50); names[i]->setBounds(x, y + 48, w, 18);
        }
        if (sw) sw->setBounds(getWidth() / 2 - 28, getHeight() - 34, 60, 26);
    }
};

class Editor : public AudioProcessorEditor {
public:
    Editor(Rack& r) : AudioProcessorEditor(r) {
        auto& s = r.s;
        for (int i = 0; i < 5; ++i) box.addItem(presets[i].name, i + 1);
        box.setSelectedId(r.current + 1, dontSendNotification);
        box.onChange = [&r, this] { r.loadPreset(box.getSelectedId() - 1); };
        addAndMakeVisible(box);
        setLookAndFeel(&look);
        addAndMakeVisible(ir); addAndMakeVisible(eqOn);
        ir.onClick = [&r, this] {
            chooser = std::make_unique<FileChooser>("Cabinet IR", File(), "*.wav;*.aif;*.aiff");
            chooser->launchAsync(FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles,
                                 [&r](const FileChooser& f) { r.loadIR(f.getResult()); });
        };
        eqAtt = std::make_unique<APVTS::ButtonAttachment>(s, "gOn", eqOn);
        for (int i = 0; i < 10; ++i) {
            auto* k = eq.add(new Slider(Slider::LinearVertical, Slider::NoTextBox)); addAndMakeVisible(k);
            k->setPopupDisplayEnabled(true, false, this);
            eqs.add(new APVTS::SliderAttachment(s, "g" + String(i), *k));
        }
        add(new Pedal(s, "WHAMMY", Colour(0xffb01030), "hOn", nullptr, {{"hSemi","Pitch"},{"hMix","Mix"}}));
        add(new Pedal(s, "COMP", Colour(0xff9b2c2c), "cOn", nullptr, {{"cSus","Sustain"}}));
        add(new Pedal(s, "WAH", Colour(0xff333333), "wOn", nullptr, {{"wPos","Pedal"},{"wAuto","Auto"}}));
        add(new Pedal(s, "DRIVE", Colour(0xff2f7d46), "dOn", "dType", {{"dGain","Drive"},{"dTone","Tone"},{"dLvl","Level"}}));
        add(new Pedal(s, "AMP + CAB", Colour(0xff6b5320), nullptr, nullptr, {{"aGain","Gain"},{"aBass","Bass"},{"aMid","Mid"},{"aTre","Treble"},{"aVol","Volume"}}));
        add(new Pedal(s, "MOD", Colour(0xff5b3a8c), "mOn", "mType", {{"mRate","Rate"},{"mDep","Depth"},{"mMix","Mix"}}));
        add(new Pedal(s, "DELAY", Colour(0xff1f5f8b), "tOn", nullptr, {{"tTime","Time"},{"tFb","Repeats"},{"tMix","Mix"}}));
        add(new Pedal(s, "REVERB", Colour(0xff2a6f73), "rOn", nullptr, {{"rSize","Size"},{"rMix","Mix"}}));
        setSize(1000, 690);
    }
    ~Editor() override { setLookAndFeel(nullptr); }
    void paint(Graphics& g) override {
        g.fillAll(Colour(0xff151515)); g.setColour(Colours::white);
        const char* hz[] { "31","62","125","250","500","1k","2k","4k","8k","16k" };
        for (int i = 0; i < 10; ++i) g.drawText(hz[i], 100 + i * 80, 666, 60, 18, Justification::centred);
        g.drawText("10-BAND EQ", 10, 560, 90, 20, Justification::left);
    }
    void resized() override {
        box.setBounds(10, 10, 260, 28); ir.setBounds(280, 10, 140, 28);
        eqOn.setBounds(20, 590, 60, 30);
        for (int i = 0; i < 10; ++i) eq[i]->setBounds(100 + i * 80, 545, 60, 120);
        for (int i = 0; i < pedals.size(); ++i) pedals[i]->setBounds((i % 5) * 200, 46 + (i / 5) * 246, 200, 246);
    }
private:
    void add(Pedal* p) { pedals.add(p); addAndMakeVisible(p); }
    Stomp look; TextButton ir { "Load Cab IR" }; ToggleButton eqOn; std::unique_ptr<FileChooser> chooser;
    OwnedArray<Slider> eq; OwnedArray<APVTS::SliderAttachment> eqs; std::unique_ptr<APVTS::ButtonAttachment> eqAtt;
    ComboBox box; OwnedArray<Pedal> pedals;
};

AudioProcessorEditor* Rack::createEditor() { return new Editor(*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Rack(); }
