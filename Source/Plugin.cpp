#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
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
                 id == "dType" ? StringArray{"Screamer","Governor","Big Fuzz","Distortion"} : StringArray{"Chorus","Flanger"}, (int) presets[0].v[i]));
        else {
            NormalisableRange<float> r(0.f, 1.f);
            if (id == "aBass" || id == "aMid" || id == "aTre") r = {-12.f, 12.f};
            if (id == "tTime") r = {40.f, 1000.f};
            if (id == "tFb") r = {0.f, .85f};
            l.add(std::make_unique<AudioParameterFloat>(ParameterID{id,1}, id, r, presets[0].v[i]));
        }
    }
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
        env = 0; smoothTime = *s.getRawParameterValue("tTime");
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
            run(pre, C::makeHighPass(sr, type == 0 ? 450.f : type == 2 ? 60.f : 140.f));
            run(mid, C::makePeakFilter(sr, 800.f, .7f, type == 0 ? 2.5f : type == 1 ? 1.8f : 1.f));
            shape(os1, block, [type, g](float x) {
                if (type == 0) return std::tanh(x * (3.f + 40.f * g));
                if (type == 1) { float y = x * (4.f + 70.f * g); return y > 0 ? std::tanh(y) : std::tanh(y * .7f) / .85f; }
                if (type == 2) return std::tanh(3.f * std::tanh(x * (10.f + 150.f * g)));
                return jlimit(-.8f, .8f, x * (5.f + 90.f * g));
            });
            run(tone, C::makeLowPass(sr, 1200.f * std::pow(6.f, t)));
            run(scoop, C::makePeakFilter(sr, 800.f, .6f, type == 2 ? .4f : 1.f));
            block.multiplyBy(lvl * .6f);
        }
        // Amp: preamp, tone stack, cabinet
        const float ag = 1.f + 30.f * get("aGain") * get("aGain");
        shape(os2, block, [ag](float x) { return std::tanh(x * ag + .15f) - std::tanh(.15f); });
        run(bass, C::makeLowShelf(sr, 150.f, .7f, Decibels::decibelsToGain(get("aBass"))));
        run(amid, C::makePeakFilter(sr, 750.f, .7f, Decibels::decibelsToGain(get("aMid"))));
        run(treble, C::makeHighShelf(sr, 2500.f, .7f, Decibels::decibelsToGain(get("aTre"))));
        run(cabHp, C::makeHighPass(sr, 85.f));
        run(cabPk, C::makePeakFilter(sr, 2400.f, 1.f, 1.6f));
        run(cabLp1, C::makeLowPass(sr, 5000.f, .8f));
        run(cabLp2, C::makeLowPass(sr, 5500.f));
        block.multiplyBy(get("aVol") * .8f);

        if (get("mOn") > .5f) {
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
        if (auto x = getXmlFromBinary(d, size)) s.replaceState(ValueTree::fromXml(*x));
    }
    int current = 0;
private:
    using Filter = dsp::ProcessorDuplicator<dsp::IIR::Filter<float>, dsp::IIR::Coefficients<float>>;
    template <typename F> static void shape(dsp::Oversampling<float>& os, dsp::AudioBlock<float>& b, F f) {
        auto up = os.processSamplesUp(b);
        for (size_t c = 0; c < up.getNumChannels(); ++c)
            for (size_t i = 0; i < up.getNumSamples(); ++i) up.getChannelPointer(c)[i] = f(up.getChannelPointer(c)[i]);
        os.processSamplesDown(b);
    }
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
        if (on) { sw = std::make_unique<ToggleButton>("ON"); addAndMakeVisible(*sw); ba = std::make_unique<APVTS::ButtonAttachment>(s, on, *sw); }
        if (typeId) {
            type = std::make_unique<ComboBox>(); addAndMakeVisible(*type);
            type->addItemList(dynamic_cast<AudioParameterChoice*>(s.getParameter(typeId))->choices, 1);
            ca = std::make_unique<APVTS::ComboBoxAttachment>(s, typeId, *type);
        }
    }
    void paint(Graphics& g) override {
        g.setColour(colour); g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(4), 10);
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
        add(new Pedal(s, "COMP", Colour(0xff9b2c2c), "cOn", nullptr, {{"cSus","Sustain"}}));
        add(new Pedal(s, "WAH", Colour(0xff333333), "wOn", nullptr, {{"wPos","Pedal"},{"wAuto","Auto"}}));
        add(new Pedal(s, "DRIVE", Colour(0xff2f7d46), "dOn", "dType", {{"dGain","Drive"},{"dTone","Tone"},{"dLvl","Level"}}));
        add(new Pedal(s, "AMP + CAB", Colour(0xff6b5320), nullptr, nullptr, {{"aGain","Gain"},{"aBass","Bass"},{"aMid","Mid"},{"aTre","Treble"},{"aVol","Volume"}}));
        add(new Pedal(s, "MOD", Colour(0xff5b3a8c), "mOn", "mType", {{"mRate","Rate"},{"mDep","Depth"},{"mMix","Mix"}}));
        add(new Pedal(s, "DELAY", Colour(0xff1f5f8b), "tOn", nullptr, {{"tTime","Time"},{"tFb","Repeats"},{"tMix","Mix"}}));
        add(new Pedal(s, "REVERB", Colour(0xff2a6f73), "rOn", nullptr, {{"rSize","Size"},{"rMix","Mix"}}));
        setSize(880, 540);
    }
    void paint(Graphics& g) override { g.fillAll(Colour(0xff151515)); }
    void resized() override {
        box.setBounds(10, 10, 260, 28);
        for (int i = 0; i < pedals.size(); ++i) pedals[i]->setBounds((i % 4) * 220, 46 + (i / 4) * 246, 220, 246);
    }
private:
    void add(Pedal* p) { pedals.add(p); addAndMakeVisible(p); }
    ComboBox box; OwnedArray<Pedal> pedals;
};

AudioProcessorEditor* Rack::createEditor() { return new Editor(*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Rack(); }
