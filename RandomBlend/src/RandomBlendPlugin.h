#pragma once
#include <FFGLSDK.h>
#include <chrono>
#include <deque>
#include <filesystem>
#include <mutex>
#include <random>
#include <string>
#include <utility>
#include <vector>
#include "ScreenSetupParser.h"
#include "SequenceFileParser.h"
#include "SliceGrid.h"
#include "StatusWriter.h"

// The BLEND-MODE version of Random: an FF_MIXER with two inputs that Resolume
// lists in its Blend Mode dropdown (on a layer, or on an effect). Same
// gate maths as ../Random (copied, kept in step by hand), but instead of gating
// one input's opacity per slice it crossfades per slice between the inputs:
//
//   inside a slice:  out = mix( dry, wet, gate * strength )
//   outside slices:  out = dry
//
// dry = inputTextures[0] (Resolume's "Dest": the layer below, or the effect's
// input), wet = inputTextures[1] ("Src": this layer, or the effect's result),
// strength = the hidden Opacity parameter the fader drives. See
// RandomBlend/CLAUDE.md for the research behind each of these.
//
// What follows is ../Random's own description of the gate logic:
//

// Sibling of Chaser (see ../Chaser/CLAUDE.md for the shared "read Advanced
// Output XML from disk, one instance covers the whole wall" architecture).
// Random has no Sequence/Pattern concept at all: it picks a random subset of
// the slice list -- every Speed interval in Auto, on each Next in Manual --
// and fades each pick out on its own. Same flat,
// group-free panel as its siblings.
//
// Uses a real (non-deterministic) RNG rather than a seeded hash: with one
// instance per wall there's no cross-instance determinism to preserve, and
// genuine randomness is what this plugin is for.
class RandomBlendPlugin : public CFFGLPlugin
{
public:
	RandomBlendPlugin();
	~RandomBlendPlugin();

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;

	FFResult SetFloatParameter( unsigned int dwIndex, float value ) override;
	float GetFloatParameter( unsigned int index ) override;

private:
	// SetParamInfo + SetParamRange for a parameter that speaks real units.
	void AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi );
	void ReloadScreensetupIfChanged();
	// Random has no sequences of its own, but it still reads the sequence
	// JSON for its "hiddenSlices" list so a slice hidden in the editor is
	// hidden for every plugin, not just the sequence-driven ones -- and, since
	// Phase B, for the editor's "views" and "envelopes" too.
	void ReloadHiddenSlicesIfChanged();
	// View dropdown: "All" + the views authored in the editor.
	void UpdateViewDropdownIfChanged();
	// The selected view, or nullptr for "All" (also when it doesn't resolve).
	const ChaserView* SelectedView() const;
	// Envelope dropdown: "Linear" + the editor's curves -- same as Chaser's.
	void UpdateEnvelopeDropdownIfChanged();
	// Sustain/Release only mean something under Linear; hidden otherwise.
	void UpdateFadeParamVisibility();
	// The selected curve, or nullptr for Linear.
	const ChaserEnvelope* SelectedEnvelope() const;
	static std::string ResolveScreensetupPath();
	// Not static any more: which sequence file this instance reads depends
	// on the Project dropdown.
	std::string ResolveSequenceFilePath() const;
	void PushSelectionHistory( std::vector< std::string > chosen, std::chrono::steady_clock::time_point when );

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

	// 0 = "All" (every slice minus hiddenSlices); 1..N = the Nth view in the
	// file. Pinned by NAME across a rebuild; empty name = All.
	int   viewIndex = 0;
	// Index 0, hidden by Arena (it never shows a mixer's first parameter) and
	// bound by name to the layer/effect opacity fader. 0..1, plain.
	float opacity = 1.0f;
	// Logged once per instance: input sizes and the opacity the host sends.
	bool loggedFirstRender = false;
	float maxSlices = 4.0f;// 1..32 slider, raw; rounded and further capped at runtime to min(maxSlices, totalSlots/2)
	int   mode      = 0;   // 0 = Auto (reshuffle every Speed interval), 1 = Manual (only on Next)
	float speed     = 0.5f;// normalized -> reshuffle interval (inverted: higher = faster)
	float echoes    = 0.0f;// hold each selection visible for this many extra intervals (fractional; slider)
	float sustain   = 0.2f;
	float release   = 0.8f;
	// 0 = Linear (Sustain/Release); 1..N = the Nth envelope in the file.
	// Pinned by NAME across a rebuild; empty name = Linear.
	int   envelopeIndex = 0;

	// -- Reshuffle state (internal, instance-local) --
	std::mt19937                          rng{ std::random_device{}() };
	std::chrono::steady_clock::time_point lastShuffleTime{ std::chrono::steady_clock::now() };
	std::deque< std::pair< std::vector< std::string >, std::chrono::steady_clock::time_point > > selectionHistory;// most-recent-first, pruned by age
	// Next presses not yet turned into selections, in press order. The
	// setter only records them: picking needs the frame's filtered slice list.
	std::vector< std::chrono::steady_clock::time_point > pendingNextPresses;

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
	// pojavila ali spremenila, in takrat se XML prebere znova (sicer bi ostalo
	// 0 rezin, dokler se kazalec sam ne spremeni). Primerja se mtime, ne le
	// obstoj, da obstoječ a pokvarjen preset ne sproži branja vsako sekundo.
	std::vector< std::string >                     missingPresetPaths;
	std::vector< std::filesystem::file_time_type > missingPresetMTimes;
	std::chrono::steady_clock::time_point          nextMissingPresetCheck{};
	std::vector< SliceInfo >        allSlicesFromFile;

	// -- Hidden-slice list, read from the same JSON the editor writes --
	std::string                     lastResolvedSequencePath;
	std::filesystem::file_time_type lastSequenceMTime{};
	bool                            lastSequenceReadable = false;
	bool                            sequenceCheckedOnce  = false;
	std::vector< std::string >      hiddenSliceNames;
	// Views and fade curves from the same file, in file order: dropdown
	// entry i is cached*[ i - 1 ] for both.
	std::vector< ChaserView >       cachedViews;
	std::vector< std::string >      lastViewDropdownNames;
	std::string                     lastSelectedViewName;
	std::vector< ChaserEnvelope >   cachedEnvelopes;
	std::vector< std::string >      lastEnvelopeDropdownNames;
	std::string                     lastSelectedEnvelopeName;
	// Which view was last reported as matching no loaded slice, so that
	// warning is logged once per view rather than once per frame.
	std::string                     lastEmptyViewWarned;
	// Visible-slice count last reported as over the texture's width (0 = not
	// truncated), so the truncation is logged once, not every frame.
	size_t                          lastTruncatedFrom = 0;
	// Ali je bil zadnji frame "vse naložene rezine so skrite", da gre prehod
	// v log enkrat, ne vsak frame.
	bool                            allHiddenLogged = false;

	// The Sequence Editor's monitor file (ChaserStatus/), rewritten at most
	// once a second from ProcessOpenGL and removed with the instance.
	// selectionsMade is its only reason to exist: a tick the monitor can see.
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
	long long    selectionsMade = 0;
};
