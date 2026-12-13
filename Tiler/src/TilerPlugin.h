#pragma once
#include <FFGLSDK.h>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>
#include "ColorParam.h"
#include "ScreenSetupParser.h"
#include "SequenceFileParser.h"
#include "SliceGrid.h"
#include "StatusWriter.h"

// Draws an animated grid of pixel tiles INSIDE every Advanced Output slice,
// optionally gated by a sequence authored in the Chaser Sequence Editor.
//
// Sibling of ../Chaser/ and, more directly, of ../Outliner/: same "read the
// ScreenSetup XML from disk, one instance covers the whole wall, mtime-gated
// live reload" foundation, and the same ChaserSequences.json. Where Outliner
// needs only two scalars per fragment (distance to the boundary, perimeter
// coordinate), Tiler needs a genuine 2D coordinate local to the slice so a
// grid can be laid over it -- see InvBilinear() in shaders/tiler.frag, which
// is the one piece of maths that exists nowhere else in this repo.
//
// Tile Size is in COMPOSITION PIXELS, not a tile count: a tile stays square
// whatever shape the slice is, and a bigger slice simply gets more tiles.
class TilerPlugin : public CFFGLPlugin
{
public:
	TilerPlugin();
	~TilerPlugin();

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;

	FFResult SetFloatParameter( unsigned int dwIndex, float value ) override;
	float GetFloatParameter( unsigned int index ) override;
	// Overridden purely to be failure-proof -- returning FF_FAIL from any
	// parameter setter makes the SDK delete the instance before InitGL ever
	// runs, with nothing logged. See the .cpp.
	FFResult SetTextParameter( unsigned int index, const char* value ) override;

private:
	// SetParamInfo + SetParamRange for a parameter that speaks real units.
	void AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi );
	void ReloadScreensetupIfChanged();
	void ReloadSequenceFileIfChanged();
	void UpdateSequenceDropdownIfChanged();
	// Keeps the View dropdown in step with the "views" in the sequence file.
	void UpdateViewDropdownIfChanged();
	void RegisterColorParam( unsigned int baseIndex, const char* label, const HSBAColor& defaultValue );
	// Per-reparse caches, so the per-frame loop does no string scans and no
	// repeated geometry -- see the .cpp.
	void RebuildStepSets();
	void RebuildSliceGeometryCache();
	static std::string ResolveScreensetupPath();
	// Not static: which sequence file this instance reads depends on the
	// Project dropdown.
	std::string ResolveSequenceFilePath() const;

	ffglex::FFGLShader shader;
	ffglex::FFGLScreenQuad quad;

	// Slice geometry + per-slice pattern data live in an RGBA32F texture rather
	// than uniform arrays: uniform arrays exceeded the hardware's 4096
	// fragment-uniform-component limit and silently refused to link. See
	// shaders/tiler.frag for the 4-row layout.
	GLuint sliceDataTexture = 0;
	// Mreza kandidatov za iskanje rezine v shaderju (glej SliceGrid.h).
	SliceGrid sliceGrid;
	// Columns the SliceData texture actually has: kMaxSlices (1024), unless the
	// driver's GL_MAX_TEXTURE_SIZE is smaller -- set in InitGL.
	size_t sliceCapacity = 1024;
	// The visible-slice count last reported as over the cap (0 = not
	// truncated), so the truncation is logged once, not every frame. Same for
	// a custom view's own count.
	size_t lastTruncatedFrom     = 0;
	size_t lastViewTruncatedFrom = 0;
	// Ali je bil zadnji frame "vse naložene rezine so skrite", da gre prehod
	// v log enkrat, ne vsak frame.
	bool allHiddenLogged = false;
	// Mirror Comp's O(N^2) partner search, keyed on its exact inputs: reused
	// verbatim while they are unchanged, recomputed the moment any differs.
	struct MirrorCompCache
	{
		bool                 valid       = false;
		float                wallCentreX = 0.0f;
		bool                 refIsAll    = true;
		std::vector< float > centreX, centreY, refCentreX, refCentreY;
		std::vector< int >   sliceKeys;
		std::vector< float > result;
	} mirrorCache;

	// -- Sequence gating (identical semantics to Outliner) --
	// Which editor project this instance reads. 0 = "Active (editor)", i.e.
	// plain ChaserSequences.json. The NAME is authoritative; the index is only
	// what the dropdown shows and is re-derived when the list changes.
	int         projectIndex = 0;
	std::string selectedProjectName;

	// Which slices this instance works on. 0 = "All" = every slice minus the
	// editor's hiddenSlices, i.e. exactly what every instance did before views
	// existed; 1..N = the custom views in the sequence file, in file order.
	// Pinned by NAME like Sequence: selectedViewName is authoritative and the
	// index is re-derived when the list changes. Empty name = "All" (kept as
	// "" rather than the label, so a custom view the user happens to call
	// "All" can't be confused with the built-in entry). This is what the real
	// product's panel calls "View".
	int         viewIndex = 0;
	std::string selectedViewName;
	// Logged when the drawn slice set changes (view picked, view edited, XML
	// reloaded), not every frame.
	std::string lastLoggedViewSummary;

	int patternIndex = 0;
	// Index into the dynamically-populated Sequence option list. As in
	// Outliner (and unlike Chaser), entry 0 is always "All Slices" and means
	// "no sequence gating": a plain Tiler tiles everything, so an unset
	// dropdown must light every slice, not none of them.
	int   sequenceIndex = 0;
	float step          = 0.0f;
	float echoes        = 0.0f;
	float sustain       = 0.2f;
	float release       = 0.8f;

	// -- Tile grid --
	// Held exactly as the host sent it (clamped, NOT rounded) so
	// GetFloatParameter hands back the same number; rounded to whole pixels
	// only where it reaches the shader.
	float tileSizePx = 80.0f;
	// 0 = Pattern (use the Mode below), 1 = Sample (the clip's own colour).
	int colorSource = 0;
	// 0 = Rainbow, 1 = Minimal, 2 = Texture, 3 = Matrix (digital rain,
	// appended last so no index moved).
	int mode = 0;

	// Two independent, additive ways to move the pattern -- see ProcessOpenGL.
	// phase is host-animated (timeline / BPM Sync / FFT) and one 0..1 sweep is
	// exactly one cycle, so it loops seamlessly. animSpeed is a free-running
	// rate in cycles per second off SharedClock; it defaults to 0 so adding the
	// effect never starts moving on its own.
	float phase     = 0.0f;
	float animSpeed = 0.0f;
	float length    = 0.25f;
	// 0..1 slider, quantised to a small integer before it reaches the shader:
	// the docs describe Seed as shuffling the deck, i.e. discrete decks rather
	// than a continuous morph.
	float seed = 0.5f;
	// Randomise and Fan Comp are STATIC per-tile/per-slice spread controls.
	// Animating either one always jumps at the loop point, because each offset
	// is a different non-integer fraction of a cycle -- Phase is the one to
	// animate.
	//
	// Randomise defaults to FULL, unlike the real product's 0. At 0 every tile
	// shares the global phase, so animating Phase or Speed blinks the entire
	// wall on and off in unison -- which is exactly what the user hit and
	// reported as "vsi kvadratki startajo na isto dobo". Tiles doing their own
	// thing is the point of this effect; lockstep is the special case, and it
	// is still one drag away.
	float randomise = 1.0f;
	float fanComp   = 0.0f;
	bool  mirrorSliceX = false;
	bool  mirrorSliceY = false;
	// Unlike Mirror Slice X/Y this is resolved in C++, because it needs every
	// slice's centroid to find each slice's mirror partner across the wall.
	bool  mirrorComp = false;

	HSBAColor tileColor{ 0.0f, 0.0f, 1.0f, 1.0f };// white

	// -- Tile shape --
	int   shape    = 0;// 0 = Square, 1 = Circle
	float radius   = 1.0f;
	float softness = 0.0f;
	bool  edgeOnly = false;

	// -- Grid --
	float     gridSizePx = 1.0f;
	HSBAColor gridColor{ 0.0f, 0.0f, 1.0f, 0.0f };// alpha 0: no grid until asked for

	bool showOriginal = false;

	// Logged once per instance, same reasoning as Chaser: viewport size,
	// uniform resolution and the computed gate are otherwise unobservable from
	// outside, and diagnosing "nothing renders" without them cost several blind
	// round trips there.
	bool loggedRenderDiagnostics = false;
	bool loggedProcessEntry      = false;
	int  instanceId              = 0;

	// -- ScreenSetup XML cache (mtime-gated; also loaded in the constructor so
	// the slice list exists before the first rendered frame) --
	std::string                     lastResolvedXmlPath;
	std::filesystem::file_time_type lastXmlMTime{};
	bool                            lastXmlReadable = false;
	bool                            xmlCheckedOnce  = false;
	// The file the slices actually came from. Differs from lastResolvedXmlPath
	// whenever AdvancedOutput.xml is just a `presetFile` pointer at a saved
	// screen setup -- and then it is the only file whose mtime moves when you
	// edit the setup in Arena.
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
	// QuadArea of each slice, parallel to allSlicesFromFile, rebuilt on every
	// reparse (RebuildSliceGeometryCache) for the column sort.
	std::vector< float >            sliceAreaFromFile;

	// -- Sequence JSON cache (same technique) --
	std::string                     lastResolvedSequencePath;
	std::filesystem::file_time_type lastSequenceMTime{};
	bool                            lastSequenceReadable = false;
	bool                            sequenceCheckedOnce  = false;
	std::vector< ChaserSequence >   cachedSequences;
	// cachedSequences' steps again, each as a hash set of slice names, so the
	// per-frame gate loop is a lookup rather than a string scan at 1024
	// slices. Parallel to cachedSequences; rebuilt by RebuildStepSets().
	std::vector< std::vector< std::unordered_set< std::string > > > cachedStepSets;
	std::vector< std::string >      hiddenSliceNames;
	std::vector< ChaserView >       cachedViews;
	// Parsed and kept so this copy of the parser stays identical to Chaser's,
	// but nothing in Tiler plays an envelope yet.
	std::vector< ChaserEnvelope >   cachedEnvelopes;
	std::vector< std::string >      lastViewDropdownNames;
	std::vector< std::string >      lastDropdownNames;
	std::string                     lastSelectedSequenceName;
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
