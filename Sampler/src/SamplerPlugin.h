#pragma once
#include <FFGLSDK.h>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>
#include "ScreenSetupParser.h"
#include "SequenceFileParser.h"
#include "SliceGrid.h"
#include "StatusWriter.h"

// Fills every Advanced Output slice with a colour sampled from the input video
// underneath that slice -- a wall of flat colour patches that follows the
// picture, the way an LED wall behind a stage "glows with" the main screen.
//
// Same foundation as Chaser/Random (see ../Chaser/CLAUDE.md): the real slice
// quads are read from the ScreenSetup XML on disk, one instance covers the
// whole wall, and the files are reloaded live on an mtime change. Like Random
// it reads the editor's sequence file only for hiddenSlices and views -- it
// has no sequence of its own; every slice in the view is lit, always.
//
// All the sampling happens in sampler.frag: the corners are already in the
// slice texture, so each fragment fetches the input at the slice's centre or
// corners directly. No CPU readback of the frame, which would stall the GPU.
class SamplerPlugin : public CFFGLPlugin
{
public:
	SamplerPlugin();
	~SamplerPlugin();

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;

	FFResult SetFloatParameter( unsigned int dwIndex, float value ) override;
	float GetFloatParameter( unsigned int index ) override;

private:
	void ReloadScreensetupIfChanged();
	// The sequence file is read only for "hiddenSlices" and "views".
	void ReloadSequenceFileIfChanged();
	// View dropdown: "All" + the views authored in the editor.
	void UpdateViewDropdownIfChanged();
	// The selected view, or nullptr for "All" (also when it doesn't resolve).
	const ChaserView* SelectedView() const;
	static std::string ResolveScreensetupPath();
	std::string        ResolveSequenceFilePath() const;

	ffglex::FFGLShader     shader;
	ffglex::FFGLScreenQuad quad;

	// Slice geometry in an RGBA32F texture, never uniform arrays -- those
	// exceeded the hardware's 4096 fragment-uniform-component limit and
	// silently refused to link (see ../Chaser/CLAUDE.md).
	GLuint sliceDataTexture = 0;
	// Mreza kandidatov za iskanje rezine v shaderju (glej SliceGrid.h).
	SliceGrid sliceGrid;

	// -- The complete visible parameter set, in panel order --
	// Which editor project this instance reads. 0 = "Active (editor)". The
	// NAME is authoritative; the index is re-derived when the list changes.
	int         projectIndex = 0;
	std::string selectedProjectName;

	// 0 = "All" (every slice minus hiddenSlices); 1..N = the Nth view in the
	// file. Pinned by NAME across a rebuild; empty name = All.
	int viewIndex = 0;
	// 0 = Center, 1 = Average, 2 = Blend -- see sampler.frag.
	int sampleMode = 1;
	// 0 = Color, 1 = Luminance.
	int colorMode = 0;
	// Off = transparent black outside the slices; on = the input shows there.
	bool showOriginal = false;

	// -- ScreenSetup XML cache (mtime-gated; also loaded in the constructor
	// so the slice list exists before the first rendered frame) --
	std::string                     lastResolvedXmlPath;
	std::filesystem::file_time_type lastXmlMTime{};
	bool                            lastXmlReadable = false;
	bool                            xmlCheckedOnce  = false;
	// The file the slices actually came from -- differs from
	// lastResolvedXmlPath when AdvancedOutput.xml is a `presetFile` pointer,
	// and is then the only file whose mtime moves on an edit in Arena.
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

	// -- Hidden slices and views, from the editor's sequence file --
	std::string                     lastResolvedSequencePath;
	std::filesystem::file_time_type lastSequenceMTime{};
	bool                            lastSequenceReadable = false;
	bool                            sequenceCheckedOnce  = false;
	std::vector< std::string >      hiddenSliceNames;
	std::vector< ChaserView >       cachedViews;
	std::vector< std::string >      lastViewDropdownNames;
	std::string                     lastSelectedViewName;
	// Which view was last reported as matching no slice, so that is logged
	// once per view rather than once per frame.
	std::string lastEmptyViewWarned;
	// Ali je bil zadnji frame "vse naložene rezine so skrite", da gre prehod
	// v log enkrat, ne vsak frame.
	bool allHiddenLogged = false;
	// Visible-slice count last reported as over the texture's width (0 = not
	// truncated), so the truncation is logged once, not every frame.
	size_t lastTruncatedFrom = 0;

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
