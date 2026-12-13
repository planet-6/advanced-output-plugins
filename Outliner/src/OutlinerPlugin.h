#pragma once
#include <FFGLSDK.h>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "ColorParam.h"
#include "DirectionsParser.h"
#include "ScreenSetupParser.h"
#include "SequenceFileParser.h"
#include "SliceGrid.h"
#include "StatusWriter.h"

// Draws an outline INSIDE every Advanced Output slice, optionally with
// tapered lines running around each slice's perimeter, optionally gated by a
// sequence authored in the Chaser Sequence Editor.
//
// Sibling of ../Chaser/: same "read the ScreenSetup XML from disk, one
// instance covers the whole wall, mtime-gated live reload" foundation, and
// the same ChaserSequences.json. The difference from ../SliceEdge/ (which is
// NOT touched by this plugin and stays as it is) is where the geometry comes
// from: SliceEdge discovers the slice shape by ray-marching a clip's alpha
// channel and needs one instance per slice; Outliner reads the real
// InputRect vertices out of the XML and covers the whole wall at once.
//
// Knowing the actual corners is what makes the stroke exact: for a point
// inside a convex quad, the distance to the boundary is just the minimum
// distance to the 4 edge lines -- no marching, no MaxSampleDist cap, and the
// perimeter coordinate the Chaser/Rainbow effects walk is exact even on
// rotated, non-rectangular slices (SliceEdge can only approximate it).
class OutlinerPlugin : public CFFGLPlugin
{
public:
	OutlinerPlugin();
	~OutlinerPlugin();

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
	// Hides whichever of Width / Fill the current Mode ignores.
	void UpdateWidthFillVisibility( bool raiseEvent );
	// Per-reparse caches, so the per-frame loop does no string scans and no
	// geometry solving -- see the .cpp.
	void RebuildStepSets();
	void RebuildSliceGeometryCache();
	static std::string ResolveScreensetupPath();
	// Not static any more: which sequence file this instance reads depends
	// on the Project dropdown.
	std::string ResolveSequenceFilePath() const;

	ffglex::FFGLShader shader;
	ffglex::FFGLScreenQuad quad;

	// Slice geometry + per-slice animation data live in an RGBA32F texture
	// rather than uniform arrays: uniform arrays exceeded the hardware's 4096
	// fragment-uniform-component limit and silently refused to link. See
	// shaders/outliner.frag for the 4-row layout.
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
	// Ali je bil zadnji frame "All, vse naložene rezine so skrite" (brez
	// obrob). Da se prehod zapiše v log enkrat, ne vsak frame.
	bool allHiddenLogged = false;

	// -- Sequence gating (identical semantics to Chaser) --
	// 0 = Off (use Sequence); 1..N select the Nth generated pattern.
	// Which editor project this instance reads. 0 = "Active (editor)",
	// i.e. plain ChaserSequences.json -- what every instance did before
	// projects were selectable. The NAME is authoritative; the index is
	// only what the dropdown shows and is re-derived when the list changes.
	int         projectIndex = 0;
	std::string selectedProjectName;

	// Which slices this instance works on. 0 = "All" = every slice minus the
	// editor's hiddenSlices, i.e. exactly what every instance did before views
	// existed; 1..N = the custom views in the sequence file, in file order.
	// Pinned by NAME like Sequence: selectedViewName is authoritative and the
	// index is re-derived when the list changes. Empty name = "All" (kept as
	// "" rather than the label, so a custom view the user happens to call
	// "All" can't be confused with the built-in entry).
	int         viewIndex = 0;
	std::string selectedViewName;
	// Logged when the drawn slice set changes (view picked, view edited, XML
	// reloaded), not every frame.
	std::string lastLoggedViewSummary;

	int patternIndex = 0;
	// Index into the dynamically-populated Sequence option list. Unlike
	// Chaser, entry 0 is always "All Slices" and means "no sequence gating":
	// a plain Outliner outlines everything, so an unset dropdown must light
	// every slice, not none of them.
	int   sequenceIndex = 0;
	float step          = 0.0f;
	float echoes        = 0.0f;
	float sustain       = 0.2f;
	float release       = 0.8f;

	// -- Outline look --
	// 0 = Pixel (stroke Width px wide), 1 = Filled (stroke Fill x the slice's
	// own inset, so Fill 1 fills every slice to its centre). See the .cpp.
	int       fillMode  = 0;
	float     widthPx   = 10.0f;
	// Defaults to 1: switching Mode to Filled should look filled straight
	// away; dialling it back to a thick per-slice border is one drag.
	float     fill      = 1.0f;
	HSBAColor outlineColor{ 0.0f, 0.0f, 1.0f, 1.0f };// white
	float     featherPx  = 0.0f;
	float     glow       = 0.0f;
	bool      secondEdge = false;
	HSBAColor innerColor{ 0.0f, 0.0f, 0.0f, 1.0f };
	float     innerOpacity = 0.0f;

	// -- Animate block (the documented Outliner animation set) --
	bool  animate = false;
	// Two independent, additive ways to move the line -- see ProcessOpenGL.
	// Phase is host-animated (timeline / BPM Sync / FFT) and one 0..1 sweep is
	// exactly one trip around, so it loops seamlessly. animSpeed is a
	// free-running rate in loops per second off SharedClock; it defaults to 0
	// so adding the effect never starts moving on its own, and so a purely
	// timeline-driven setup behaves exactly as authored.
	float phase     = 0.0f;
	float animSpeed = 0.0f;
	// Fan and Randomise are STATIC per-slice spread controls. Animating either
	// one always jumps at the loop point, because each slice's offset is a
	// different non-integer fraction of the perimeter -- Phase is the one to
	// animate.
	float fan       = 0.0f;
	float randomise = 0.0f;
	float lineLength    = 1.0f;
	// A slider, so held as the raw float the host sent (GetFloatParameter must
	// hand back exactly that); rounded to a whole line count where it's used.
	float lineCount     = 1.0f;
	bool  oddEven       = false;
	bool  flipDirection = false;

	bool showOriginal = false;

	// -- Effect block, ported from SliceEdge (0=None, 1=Rotating Rays,
	// 2=Side To Side, 3=Up & Down, 4=Chaser, 5=Rainbow) --
	int       effectType = 0;
	bool      symmetry   = false;
	HSBAColor effectColor1{ 0.0f, 1.0f, 1.0f, 1.0f };
	HSBAColor effectColor2{ 0.6f, 1.0f, 1.0f, 1.0f };
	// Raw slider value, same as lineCount; rounded before it reaches the shader.
	float     effectCycles = 1.0f;
	float     effectSpeed  = 1.0f;

	// Logged once per instance, same reasoning as Chaser: viewport size,
	// uniform resolution and the computed gate are otherwise unobservable
	// from outside, and diagnosing "nothing renders" without them cost
	// several blind round trips there.
	bool loggedRenderDiagnostics = false;
	bool loggedProcessEntry      = false;
	int  instanceId              = 0;

	// -- ScreenSetup XML cache (mtime-gated; also loaded in the constructor
	// so the slice list exists before the first rendered frame) --
	std::string                     lastResolvedXmlPath;
	std::filesystem::file_time_type lastXmlMTime{};
	bool                            lastXmlReadable = false;
	bool                            xmlCheckedOnce  = false;
	// The file the slices actually came from. Differs from
	// lastResolvedXmlPath whenever AdvancedOutput.xml is just a `presetFile`
	// pointer at a saved screen setup -- and then it is the only file whose
	// mtime moves when you edit the setup in Arena.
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
	// Parallel to allSlicesFromFile, rebuilt on every reparse
	// (RebuildSliceGeometryCache): QuadArea for the column sort, and the
	// inset Filled mode scales.
	std::vector< float >            sliceAreaFromFile;
	std::vector< float >            sliceInsetFromFile;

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
	// but nothing in Outliner plays an envelope yet.
	std::vector< ChaserEnvelope >   cachedEnvelopes;
	// Per-slice travel direction from the optional "directions" key of the
	// same file (DirectionsParser, a verbatim copy of ../Wiper's), keyed by
	// slice name. Only entries that are NOT "auto" are kept, so an older file
	// without the key -- or one with every slice on auto -- leaves this empty
	// and the per-frame loop never even looks a name up. Reparsed on exactly
	// the same mtime gate as the sequences.
	std::unordered_map< std::string, OutlinerDirection > sliceDirections;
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
