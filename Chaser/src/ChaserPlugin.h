#pragma once
#include <FFGLSDK.h>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>
#include "ScreenSetupParser.h"
#include "SequenceFileParser.h"
#include "SliceGrid.h"
#include "StatusWriter.h"

// Reads Resolume's Advanced Output ScreenSetup XML directly from disk (the
// same file Resolume itself keeps up to date -- there is no live FFGL/
// Resolume API for this, but the saved preset file is fully information-
// equivalent and always current; see Chaser/CLAUDE.md). ONE Chaser instance
// covers the whole wall: place it on a layer, and it gates that layer's
// opacity per real slice rectangle according to the sequence selected.
//
// Deliberately a *pure sequence player*, exactly like the real Hybrid
// Constructs Chaser plugin: the only controls are Scaling, Sequence, Step,
// Echoes, Sustain, Release (+ Project, Pattern and Envelope, added since),
// in one flat list with no parameter groups.
// Everything else (algorithmic Patterns, Screen Filter, path overrides,
// On/Off Opacity...) was removed on request -- see Chaser/CLAUDE.md.
// Blend Mode and Opacity come from Resolume itself, not from this plugin.
class ChaserPlugin : public CFFGLPlugin
{
public:
	ChaserPlugin();
	~ChaserPlugin();

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;

	FFResult SetFloatParameter( unsigned int dwIndex, float value ) override;
	float GetFloatParameter( unsigned int index ) override;
	// Overridden purely to be failure-proof -- see the .cpp for why
	// returning FF_FAIL from any parameter setter is catastrophic here.
	FFResult SetTextParameter( unsigned int index, const char* value ) override;

private:
	// SetParamInfo + SetParamRange for a parameter that speaks real units.
	void AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi );
	void ReloadScreensetupIfChanged();
	void ReloadSequenceFileIfChanged();
	// Rebuilds cachedStepSets from cachedSequences.
	void RebuildStepSets();
	void UpdateSequenceDropdownIfChanged();
	// Envelope dropdown: "Linear" + the curves authored in the editor.
	void UpdateEnvelopeDropdownIfChanged();
	// Sustain/Release only mean something under Linear; hidden otherwise.
	void UpdateFadeParamVisibility();
	// The selected curve, or nullptr for Linear (also when the selection
	// doesn't resolve, e.g. the file is momentarily unreadable).
	const ChaserEnvelope* SelectedEnvelope() const;
	static std::string ResolveScreensetupPath();
	// Not static any more: which sequence file this instance reads depends on
	// the Project dropdown.
	std::string ResolveSequenceFilePath() const;

	ffglex::FFGLShader shader;
	ffglex::FFGLScreenQuad quad;

	// Slice geometry + per-slice opacity live in an RGBA32F texture rather
	// than uniform arrays: uniform arrays exceeded the hardware's 4096
	// fragment-uniform-component limit and silently refused to link. See
	// shaders/chaser.frag for the layout.
	GLuint sliceDataTexture = 0;
	// Mreza kandidatov za iskanje rezine v shaderju (glej SliceGrid.h).
	SliceGrid sliceGrid;

	// -- The complete visible parameter set, in panel order --
	// Which editor project this instance reads. 0 = "Active (editor)", i.e.
	// plain ChaserSequences.json -- what every instance did before projects
	// were selectable, so an untouched dropdown behaves exactly as before.
	// The NAME is what's authoritative; the index is only what the dropdown
	// shows, and is re-derived whenever the project list changes.
	int         projectIndex = 0;
	std::string selectedProjectName;

	// 0=Mask, 1=Fill, 2=Stretch (shader: ScaledSample). Defaults to MASK, not
	// the reference product's Fill: Resolume stores a parameter in the .avc
	// only when it differs from the declared default, and several of the
	// user's saved instances carry no Scaling entry at all -- they take
	// whatever this default is. While Fill rendered as Mask the old default
	// of 1 was harmless; with Fill real, keeping it would have re-projected
	// the whole clip into every slice of those saved shows on load.
	int scaling = 0;
	// Index into the dynamically-populated Sequence option list (rebuilt
	// from ChaserSequences.json at runtime; Resolume renders it as buttons
	// when there are few sequences and as a dropdown when there are many).
	int sequenceIndex = 0;
	// 0 = Off (use Sequence); 1..N select the Nth generated pattern.
	int patternIndex  = 0;
	// Normalized [0,1]; denormalized each frame against the CURRENT
	// sequence's step count, so animating Step across its full range with
	// BPM Sync/Timeline/FFT plays exactly one pass through the sequence
	// however many steps it has.
	float step = 0.0f;
	float echoes  = 0.0f;// hold each step visible for this many extra steps (fractional; slider)
	float sustain = 0.2f;// fraction of the window held fully visible
	float release = 0.8f;// fraction of the window by which the fade reaches 0
	// 0 = Linear (Sustain/Release); 1..N = the Nth envelope in the file.
	// Pinned by NAME across a rebuild like Sequence; empty name = Linear.
	int envelopeIndex = 0;

	// Logged once per instance on the first rendered frame. Cheap, and the
	// only way to see what the plugin actually sees at render time --
	// viewport size, uniform-location resolution and the computed gate --
	// none of which is observable from outside. Keep it: diagnosing
	// "nothing renders" without it cost several blind round trips.
	bool loggedRenderDiagnostics = false;
	// Logged at the very TOP of ProcessOpenGL, before the input-texture
	// early return, so "Resolume never calls us" and "Resolume calls us but
	// hands us no texture" are distinguishable -- they need completely
	// different fixes and are otherwise indistinguishable from outside.
	bool loggedProcessEntry = false;
	// Instance identity, so the log shows whether an instance is created and
	// then immediately destroyed (the SDK deletes the instance if any
	// parameter setter fails) versus never created for rendering at all.
	int instanceId = 0;

	// -- ScreenSetup XML cache (mtime-gated; also loaded in the constructor
	// so the slice list exists before the first rendered frame) --
	std::string                     lastResolvedXmlPath;
	std::filesystem::file_time_type lastXmlMTime{};
	bool                            lastXmlReadable = false;
	bool                            xmlCheckedOnce  = false;
	// The file the slices actually came from. Differs from
	// lastResolvedXmlPath whenever AdvancedOutput.xml is just a
	// `presetFile` pointer at a saved screen setup -- and then it is the
	// only file whose mtime moves when you edit the setup in Arena, so it
	// has to be watched as well or the reload never fires.
	std::string                     lastGeometryPath;
	std::filesystem::file_time_type lastGeometryMTime{};
	// AdvancedOutput.xml kaze na presetFile, ki ga ni: poti, kjer smo ga
	// iskali, in njihov mtime ob zadnjem branju (min() = datoteke ni). Dokler
	// seznam ni prazen, se najvec enkrat na sekundo preveri, ali se je katera
	// pojavila ali spremenila, in takrat ponovno prebere (sicer bi ostalo 0
	// rezin, dokler se kazalec sam ne spremeni). Primerja se mtime, ne samo
	// obstoj, da obstojec a pokvarjen preset ne sprozi branja vsako sekundo.
	std::vector< std::string >                     missingPresetPaths;
	std::vector< std::filesystem::file_time_type > missingPresetMTimes;
	std::chrono::steady_clock::time_point          nextMissingPresetCheck{};
	std::vector< SliceInfo >        allSlicesFromFile;

	// -- Sequence JSON cache (same technique) --
	std::string                     lastResolvedSequencePath;
	std::filesystem::file_time_type lastSequenceMTime{};
	bool                            lastSequenceReadable = false;
	bool                            sequenceCheckedOnce  = false;
	std::vector< ChaserSequence >   cachedSequences;
	// Slice names switched off in the Sequence Editor's slice list. These
	// are dropped from the plugin's slice list entirely: never lit, and
	// excluded from the shader's hit test, so an overlapping slice
	// underneath a hidden one becomes reachable.
	std::vector< std::string >     hiddenSliceNames;
	// cachedSequences' steps again, each as a hash set of slice names, so
	// the per-frame gate loop is a lookup rather than a string scan at 1024
	// slices. Parallel to cachedSequences; rebuilt by RebuildStepSets().
	std::vector< std::vector< std::unordered_set< std::string > > > cachedStepSets;
	// The visible-slice count last reported as over kMaxSlices (0 = not
	// truncated), so the truncation is logged once, not every frame.
	size_t                          lastTruncatedFrom = 0;
	// Ali je bil zadnji frame "vse nalozene rezine so skrite" (stena crna).
	// Da se prehod zapise v log enkrat, ne vsak frame.
	bool                            allHiddenLogged = false;
	// Two dropdowns over one flat sequence list: the generated patterns and
	// the user's own. The index vectors map a dropdown position back to a
	// slot in cachedSequences, so neither dropdown has to care where its
	// entries sit in the file.
	std::vector< std::string >      lastDropdownNames;// avoids redundant SetParamElements calls
	std::string                     lastSelectedSequenceName;// preserves selection by name across a rebuild
	// Fade curves from the same file ("envelopes"), in file order, so
	// Envelope dropdown entry i is cachedEnvelopes[ i - 1 ].
	std::vector< ChaserEnvelope >   cachedEnvelopes;
	std::vector< std::string >      lastEnvelopeDropdownNames;
	std::string                     lastSelectedEnvelopeName;

	std::vector< size_t >           userSequenceIndices;
	std::vector< std::string >      lastPatternDropdownNames;
	std::string                     lastSelectedPatternName;
	std::vector< size_t >           patternSequenceIndices;

	// The Sequence Editor's monitor file (ChaserStatus/), rewritten at most
	// once a second from ProcessOpenGL and removed with the instance.
	StatusWriter status;

	// Resolume calls the parameter setters on its own threads ("Input
	// Controller" for a dropdown click, MIDI, OSC) while ProcessOpenGL runs on
	// the render thread. The Project setter reloads the sequence file and so
	// rebuilds the same containers ProcessOpenGL is walking; unguarded, the two
	// freed the same vector at once and took Arena down (Delayer crash,
	// 2026-12-02). Every setter and ProcessOpenGL hold this. Recursive: nekoc je seznam
	// projektov klical SetFloatParameter iz ProcessOpenGL; ostane, ker nic
	// ne stane in varuje pred ponovnim vstopom.
	std::recursive_mutex stateMutex;
};
