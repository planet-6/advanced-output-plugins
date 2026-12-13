#pragma once
#include <FFGLSDK.h>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>
#include "DelayMath.h"
#include "ScreenSetupParser.h"
#include "SequenceFileParser.h"
#include "SliceGrid.h"
#include "StatusWriter.h"

// Planet 6 Delayer. Sibling of Chaser (see ../Chaser/CLAUDE.md for the shared
// "read Advanced Output XML from disk, one instance covers the whole wall"
// architecture): the chosen sequence's step index becomes a TIME OFFSET. The
// slices of the first step show the input as it is, each later step shows it
// progressively later, the last step `Delay` late.
//
// Every frame the input is copied into a GPU history (a set of
// GL_TEXTURE_2D_ARRAY chunks at Quality-scaled resolution); one full-screen
// pass then finds each pixel's slice (first match wins, smallest quad first)
// and samples that slice's past frame. See ../Delayer/CLAUDE.md.
class DelayerPlugin : public CFFGLPlugin
{
public:
	DelayerPlugin();
	~DelayerPlugin();

	FFResult InitGL( const FFGLViewportStruct* vp ) override;
	FFResult ProcessOpenGL( ProcessOpenGLStruct* pGL ) override;
	FFResult DeInitGL() override;

	FFResult SetFloatParameter( unsigned int dwIndex, float value ) override;
	float GetFloatParameter( unsigned int index ) override;
	// Overridden purely to be failure-proof -- returning FF_FAIL from any
	// parameter setter makes the SDK delete the instance (Chaser/CLAUDE.md).
	FFResult SetTextParameter( unsigned int index, const char* value ) override;

	// What the history currently is, for logs and the offscreen harness.
	int HistoryWidth() const { return storageWidth; }
	int HistoryHeight() const { return storageHeight; }
	int HistoryCapacity() const { return history.Capacity(); }
	int HistoryFrames() const { return history.Size(); }

protected:
	// Seconds on an instance-local steady clock. Virtual only so the offscreen
	// harness can run the real class on a fake clock (exact frame times);
	// nothing in the plugin overrides it.
	virtual double NowSeconds() const;

private:
	// SetParamInfo + SetParamRange for a parameter that speaks real units.
	void AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi );
	void ReloadScreensetupIfChanged();
	void ReloadSequenceFileIfChanged();
	void RebuildStepSets();
	void UpdateSequenceDropdownIfChanged();
	void UpdateDelayDisplayName();
	static std::string ResolveScreensetupPath();
	std::string        ResolveSequenceFilePath() const;

	// -- GPU history --
	// Brings the storage to the wanted resolution (debounced) and depth (one
	// chunk per frame at most). Never fails: on any GL error the history just
	// stays shallower, and every slice falls back to the oldest frame held.
	void UpdateStorage( double now, int neededFrames );
	// One GL_TEXTURE_2D_ARRAY of `layers` RGBA8 layers; 0 on a GL error.
	GLuint CreateChunk( int layers, int width, int height );
	void ReplaceStorage( int width, int height, int neededFrames );
	void FreeStorage();
	void CaptureInput( const FFGLTextureStruct& input, int slot );
	void LogBudgetClampIfChanged( int neededFrames, int budgetFrames, float fps );

	ffglex::FFGLShader     shader;       // the delay pass
	ffglex::FFGLShader     captureShader;// input -> one history layer
	ffglex::FFGLScreenQuad quad;
	GLuint                 sliceDataTexture = 0;
	// Mreza kandidatov za iskanje rezine v shaderju (glej SliceGrid.h).
	SliceGrid sliceGrid;
	GLuint                 dummyArray       = 0;// bound to unused Ring units
	GLuint                 captureFbo       = 0;
	GLuint                 copyReadFbo      = 0;

	std::vector< GLuint > chunkTextures;
	std::vector< int >    chunkSizes;
	int                   storageWidth  = 0;
	int                   storageHeight = 0;
	int                   maxArrayLayers = 256;// GL_MAX_ARRAY_TEXTURE_LAYERS, read in InitGL
	delay::History        history;
	delay::FpsEstimator   fps;
	double                lastCallSeconds    = -1.0;
	double                resizePendingSince = -1.0;
	int                   pendingWidth       = 0;
	int                   pendingHeight      = 0;
	int                   lastClampLogged    = -1;
	bool                  allocationFailed   = false;

	// -- Parameter state, in panel order --
	int         projectIndex = 0;
	std::string selectedProjectName;
	int         patternIndex  = 0;
	int         sequenceIndex = 0;
	float       delayValue    = 1.0f;// in `unit`
	int         unitIndex     = 1;   // 0 Frames, 1 Seconds, 2 Beats
	float       quality       = 75.0f;// percent
	bool        reverse       = false;
	float       autoResetMinutes = 1.0f;
	bool        showOriginal  = false;

	bool loggedRenderDiagnostics = false;
	bool loggedProcessEntry      = false;
	int  instanceId              = 0;

	std::chrono::steady_clock::time_point clockOrigin{ std::chrono::steady_clock::now() };

	// -- ScreenSetup XML cache (same technique as Chaser) --
	std::string                     lastResolvedXmlPath;
	std::filesystem::file_time_type lastXmlMTime{};
	bool                            lastXmlReadable = false;
	bool                            xmlCheckedOnce  = false;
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
	std::vector< std::string >      hiddenSliceNames;
	std::vector< std::vector< std::unordered_set< std::string > > > cachedStepSets;
	size_t                          lastTruncatedFrom = 0;
	// Ali je bil zadnji frame "vse naložene rezine so skrite" (vse kot zunaj
	// rezin). Da se prehod zapiše v log enkrat, ne vsak frame.
	bool                            allHiddenLogged = false;
	// Ali je LocateSlot v zadnjem frameu odpovedal (rezina je zato pokazala
	// živo sliko namesto zakasnjene). Log enkrat na prehod, ne vsak frame.
	bool                            locateSlotFailureLogged = false;

	std::vector< std::string > lastDropdownNames;
	std::string                lastSelectedSequenceName;
	std::vector< size_t >      userSequenceIndices;
	std::vector< std::string > lastPatternDropdownNames;
	std::string                lastSelectedPatternName;
	std::vector< size_t >      patternSequenceIndices;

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
