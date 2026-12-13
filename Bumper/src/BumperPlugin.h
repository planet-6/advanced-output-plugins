#pragma once
#include <FFGLSDK.h>
#include <chrono>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>
#include "ScreenSetupParser.h"
#include "SequenceFileParser.h"
#include "SliceGrid.h"
#include "StatusWriter.h"

// Sibling of Chaser (see ../Chaser/CLAUDE.md for the shared "read Advanced
// Output XML from disk, one instance covers the whole wall" architecture)
// with a hands-on percussive transport instead of an animatable Step:
// Next/Previous tap buttons, a Blast auto-advance, and an Auto Reset idle
// timer. Same flat, group-free panel layout as Chaser, matching the real
// product. Blend Mode and Opacity come from Resolume itself.
//
// Unlike Chaser, Bumper needs its own instance-local std::chrono clock
// (NOT shared/static): there's only ever one Bumper instance per wall, so
// no cross-instance sync problem, just per-instance "when was the last tap"
// bookkeeping for Blast pacing, Auto Reset, and the fade envelope.
class BumperPlugin : public CFFGLPlugin
{
public:
	BumperPlugin();
	~BumperPlugin();

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;

	FFResult SetFloatParameter( unsigned int dwIndex, float value ) override;
	float GetFloatParameter( unsigned int index ) override;

private:
	// SetParamInfo + SetParamRange for a parameter that speaks real units.
	void AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi );
	void ReloadScreensetupIfChanged();
	void ReloadSequenceFileIfChanged();
	// Rebuilds cachedStepSets from cachedSequences.
	void RebuildStepSets();
	void UpdateSequenceDropdownIfChanged();
	// Envelope dropdown: "Linear" + the curves authored in the editor --
	// same as Chaser's.
	void UpdateEnvelopeDropdownIfChanged();
	// Sustain/Release only mean something under Linear; hidden otherwise.
	void UpdateFadeParamVisibility();
	// The selected curve, or nullptr for Linear.
	const ChaserEnvelope* SelectedEnvelope() const;
	static std::string ResolveScreensetupPath();
	// Not static any more: which sequence file this instance reads depends
	// on the Project dropdown.
	std::string ResolveSequenceFilePath() const;
	void PushStepHistory( int stepIndex, std::chrono::steady_clock::time_point when );

	ffglex::FFGLShader shader;
	ffglex::FFGLScreenQuad quad;

	// Slice geometry + per-slice opacity live in an RGBA32F texture rather
	// than uniform arrays, which exceeded the hardware's 4096
	// fragment-uniform-component limit -- see ../Chaser/src/ChaserPlugin.h.
	GLuint sliceDataTexture = 0;
	// Mreza kandidatov za iskanje rezine v shaderju (glej SliceGrid.h).
	SliceGrid sliceGrid;

	// -- The complete visible parameter set, in panel order --
	// Which editor project this instance reads. 0 = "Active (editor)",
	// i.e. plain ChaserSequences.json -- what every instance did before
	// projects were selectable. The NAME is authoritative; the index is
	// only what the dropdown shows and is re-derived when the list changes.
	int         projectIndex = 0;
	std::string selectedProjectName;

	// 0=Mask, 1=Fill, 2=Stretch (shader: ScaledSample). Defaults to MASK, not
	// the reference product's Fill: Resolume stores a parameter in the .avc
	// only when it differs from the declared default, and several of the
	// user's saved instances carry no Scaling entry at all -- they take
	// whatever this default is. While Fill rendered as Mask the old default
	// of 1 was harmless; with Fill real, keeping it would have re-projected
	// the whole clip into every slice of those saved shows on load.
	int scaling       = 0;
	int sequenceIndex = 0;
	// 0 = Off (use Sequence); 1..N select the Nth generated pattern.
	int patternIndex  = 0;// index into the dynamically-populated Sequence option list
	// Next/Previous are FF_TYPE_EVENT momentary buttons -- handled entirely
	// inside SetFloatParameter, no persistent value to store.
	bool  blastHeld       = false;
	float blastSpeed      = 0.4f;// normalized -> 0.5..20 steps/sec
	bool  autoReset       = true;
	float resetDelayParam = 0.2f;// normalized -> 0.5..10 seconds
	float fadeSpeed       = 0.5f;// normalized -> per-step envelope duration (inverted)
	float echoes          = 0.0f;// real units 0..8 (ranged slider): extra step-durations of hold
	float sustain         = 0.2f;
	float release         = 0.8f;
	// 0 = Linear (Sustain/Release); 1..N = the Nth envelope in the file.
	// Pinned by NAME across a rebuild; empty name = Linear.
	int envelopeIndex = 0;

	// -- Transport state (internal, instance-local) --
	int                                   currentStepIndex = 0;// unbounded; wrapped only where used
	std::chrono::steady_clock::time_point lastAdvanceTime{ std::chrono::steady_clock::now() };
	std::deque< std::pair< int, std::chrono::steady_clock::time_point > > stepHistory;// most-recent-first, pruned by age (see kHistoryCap)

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
	// AdvancedOutput.xml kaže na presetFile, ki ga ni: poti, kjer smo ga
	// iskali, in njihov mtime ob zadnjem branju (min() = datoteke ni). Dokler
	// seznam ni prazen, se največ enkrat na sekundo preveri, ali se je katera
	// pojavila ali spremenila, in takrat ponovno prebere (sicer bi ostalo 0
	// rezin, dokler se kazalec sam ne spremeni). Primerja se mtime, ne samo
	// obstoj, da obstoječ a pokvarjen preset ne sproži branja vsako sekundo.
	// Enako kot v Chaserju.
	std::vector< std::string >                     missingPresetPaths;
	std::vector< std::filesystem::file_time_type > missingPresetMTimes;
	std::chrono::steady_clock::time_point          nextMissingPresetCheck{};
	std::vector< SliceInfo >        allSlicesFromFile;

	// -- Sequence JSON cache --
	std::string                     lastResolvedSequencePath;
	std::filesystem::file_time_type lastSequenceMTime{};
	bool                            lastSequenceReadable = false;
	bool                            sequenceCheckedOnce  = false;
	std::vector< ChaserSequence >   cachedSequences;
	// Slice names hidden in the Sequence Editor -- dropped entirely, see
	// ../Chaser/src/ChaserPlugin.h.
	std::vector< std::string >     hiddenSliceNames;
	// cachedSequences' steps as hash sets of slice names, parallel to it --
	// a lookup per slice per history entry instead of a string scan.
	std::vector< std::vector< std::unordered_set< std::string > > > cachedStepSets;
	// Visible-slice count last reported as over kMaxSlices (0 = not truncated).
	size_t                          lastTruncatedFrom = 0;
	// Ali je bil zadnji frame "vse naložene rezine so skrite" (stena črna).
	// Da se prehod zapiše v log enkrat, ne vsak frame.
	bool                            allHiddenLogged = false;
	// Two dropdowns over one flat sequence list -- same split as Chaser, see
	// Chaser/CLAUDE.md. The index vectors map a dropdown position back to a
	// slot in cachedSequences.
	std::vector< size_t >           userSequenceIndices;
	std::vector< std::string >      lastPatternDropdownNames;
	std::string                     lastSelectedPatternName;
	std::vector< size_t >           patternSequenceIndices;
	std::vector< std::string >      lastDropdownNames;
	std::string                     lastSelectedSequenceName;
	// Fade curves from the same file, in file order: Envelope dropdown entry
	// i is cachedEnvelopes[ i - 1 ].
	std::vector< ChaserEnvelope >   cachedEnvelopes;
	std::vector< std::string >      lastEnvelopeDropdownNames;
	std::string                     lastSelectedEnvelopeName;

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
