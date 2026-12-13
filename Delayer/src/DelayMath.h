#pragma once
#include <cstdint>
#include <deque>
#include <utility>
#include <vector>

// Everything Delayer decides on the CPU, as free functions and one small
// class with no GL and no plugin state, so tools/test_delayer.cpp drives the
// exact code the plugin runs (Wiper's WipeMath pattern).
//
// Vocabulary used throughout:
//   play position -- where a slice sits in the order the sequence is PLAYED:
//                    0 = first step (no delay) ... stepCount-1 = last step
//                    (maximum delay). Reverse plays the sequence backwards,
//                    so it changes the play position, nothing else.
//   age           -- how many frames back a slice looks: 0 = this frame
//                    (drawn straight from the live input), 1 = the previous
//                    captured frame, ...
//   slot          -- one physical layer of the GPU history, numbered
//                    0..capacity-1 across all chunks (see LocateSlot).
namespace delay
{
enum class Unit
{
	Frames  = 0,
	Seconds = 1,
	Beats   = 2,
};

Unit UnitFromIndex( int index );// anything unknown -> Seconds (the default)

// What a host may hand us is not trusted: Resolume sends its BPM through
// FF_SET_BEATINFO, but a host that never calls it leaves the SDK's own 120,
// and a NaN / 0 / negative BPM must not turn into an infinite delay.
constexpr float kDefaultBpm = 120.0f;
constexpr float kMinBpm     = 1.0f;
constexpr float kMaxBpm     = 999.0f;
float           SanitizeBpm( float bpm );

// Frame rate estimate bounds. 60 until measured.
constexpr float kDefaultFps = 60.0f;
constexpr float kMinFps     = 1.0f;
constexpr float kMaxFps     = 240.0f;

// -- Step -> delay ------------------------------------------------------------

// Play position of a slice: the FIRST step (in play order) that contains it,
// or -1 when no step does. `inStep( s )` answers for step index s of the
// sequence as written. Reverse is "the equivalent of a reverse-order sequence"
// (Hybrid Constructs' wording): the play order runs from the last written step
// to the first, and the FIRST containing step in THAT order wins -- so a slice
// in steps 1 and 3 of 5 plays at position 1 forwards and position 1 (step 3)
// reversed, exactly what the reversed sequence would give.
template< class InStep >
int PlayPosition( int stepCount, bool reverse, InStep inStep )
{
	for( int p = 0; p < stepCount; ++p )
	{
		const int s = reverse ? stepCount - 1 - p : p;
		if( inStep( s ) )
			return p;
	}
	return -1;
}

// Fraction of the maximum delay for a play position: 0 for the first step,
// 1 for the last, linear between. A one-step sequence (and the "All Slices"
// placeholder, which is one step holding the whole wall) is all 0.
float StepFraction( int playPosition, int stepCount );

// The Delay slider in seconds. Frames have no fixed duration, so Frames
// converts with the measured frame rate; Beats with the host BPM.
double DelaySeconds( float delay, Unit unit, float bpm, float fps );

// Frames of history (including the current frame) needed to show `delay`.
// Frames is exact: ceil(delay) + 1. Seconds/Beats are converted with the
// current fps estimate and given 10 % + 2 frames of headroom, so a frame rate
// that wobbles upwards doesn't immediately run the oldest frame off the end.
int FramesNeeded( float delay, Unit unit, float bpm, float fps );

// Age in frames for the Frames unit: delay x fraction, rounded half up.
int FrameAge( float delayFrames, float fraction );

// -- VRAM ---------------------------------------------------------------------

// The history is RGBA8: 4 bytes a pixel. Budget per instance; the reference
// plugin's own warning is "two seconds of 3840x2160@60 = 4 GB per instance".
constexpr std::uint64_t kBytesPerPixel   = 4;
constexpr std::uint64_t kVramBudgetBytes = 2ull * 1024ull * 1024ull * 1024ull;// 2 GiB

std::uint64_t FrameBytes( int width, int height );

// How many history frames fit in `budgetBytes` at width x height, also capped
// at `maxFramesTotal` (what the chunk layout can address). >= 0.
int BudgetFrames( int width, int height, std::uint64_t budgetBytes, int maxFramesTotal );

// The history lives in up to kMaxChunks GL_TEXTURE_2D_ARRAYs that are ADDED
// as the needed depth grows, never reallocated -- so raising Delay costs one
// chunk allocation, not a copy of the whole history. Chunk sizes double
// (4, 8, 16, ...), so the waste is at most 2x and a long delay needs few
// chunks; each is capped at the GL layer limit and at the budget left.
constexpr int kMaxChunks      = 10;
constexpr int kFirstChunkSize = 4;

// Layers for the next chunk, or 0 when nothing more is needed or allowed.
//   chunkCount / allocated  -- chunks and total layers already allocated
//   needed                  -- FramesNeeded(); <= 1 needs no history at all
int NextChunkLayers( int chunkCount, int allocated, int needed, int budgetFrames, int maxLayersPerChunk );

// Slot -> (chunk, layer) given the chunk sizes in allocation order. False
// when the slot is past the end.
bool LocateSlot( int slot, const std::vector< int >& chunkSizes, int& chunk, int& layer );

// -- Resolution ---------------------------------------------------------------

// Quality (0..100 %) scales the composition size; below 5 % behaves as 5 %
// (a 0x0 texture is not a resolution). Each side is at least 1 pixel.
constexpr float kMinQualityPercent = 5.0f;
void            HistorySize( int viewportWidth, int viewportHeight, float qualityPercent, int& outWidth, int& outHeight );

// -- Time ---------------------------------------------------------------------

// Auto Reset: the history is flushed when the host hasn't called for longer
// than `minutes` (a layer that stopped and starts again must not play frames
// from before the pause). lastCall < 0 means "never called".
bool ShouldAutoReset( double lastCallSeconds, double nowSeconds, float minutes );

// Frame-rate estimate from the intervals between ProcessOpenGL calls: an
// exponential average, ignoring a non-positive interval and anything longer
// than a second (a pause is not a frame rate).
class FpsEstimator
{
public:
	void  Tick( double nowSeconds );
	float Fps() const;
	void  Reset();

private:
	double last        = -1.0;
	double avgInterval = 1.0 / kDefaultFps;
};

// -- History ------------------------------------------------------------------

// Which physical slot holds which past frame, newest first, with each frame's
// capture time. Push() hands out a never-used slot while there is one and
// recycles the OLDEST frame's slot once full -- with all slots added up front
// that is exactly a ring (frame n lands in slot n mod capacity); with slots
// added later (a grown Delay) the order stays continuous because new slots are
// simply used before anything is recycled.
class History
{
public:
	struct Entry
	{
		int    slot = 0;
		double time = 0.0;
	};

	// Make slots [first, first+count) available (a new chunk).
	void AddSlots( int first, int count );
	// Record a new frame captured at `time`; returns the slot to draw it into,
	// or -1 when there are no slots at all.
	int  Push( double time );
	// Forget every frame; all slots become free (Auto Reset).
	void Clear();
	// Forget everything including the slots (storage freed).
	void Reset();

	int Capacity() const { return capacity; }
	int Size() const { return static_cast< int >( entries.size() ); }

	// age 0 = newest. Clamped to the oldest frame held. Precondition: Size() > 0.
	const Entry& AtAge( int age ) const;
	// Age of the frame whose capture time is nearest `targetTime` (ties go to
	// the newer frame). Older than everything held -> the oldest frame.
	// Size() == 0 -> 0.
	int AgeForTime( double targetTime ) const;

	// Storage is being replaced by `newCapacity` fresh slots (a Quality or
	// resolution change). Keeps the newest min(Size, newCapacity) frames,
	// renumbers them 0..k-1 (newest = 0) and returns the (oldSlot, newSlot)
	// pairs the caller must copy on the GPU before freeing the old storage.
	std::vector< std::pair< int, int > > Migrate( int newCapacity );

private:
	std::deque< Entry > entries;// newest first
	std::deque< int >   freeSlots;// used front to back
	int                 capacity = 0;
};

// Zakasnitev v sekundah, ki jo najgloblje zakasnjena rezina ta hip res
// kaže. maxFraction = največji StepFraction med rezinami, ki so v kakšnem
// koraku (1 pri večkoračni sekvenci, 0 brez sekvence ali pri enem koraku).
// Rezultat je now minus čas zajema okvirja, ki ga za ta delež izbere ista
// pot kot v ProcessOpenGL (Frames: FrameAge, Seconds/Beats: AgeForTime),
// omejena na najstarejši okvir v zgodovini. Manj od maxDelaySeconds, dokler
// zgodovina še ni dovolj globoka (pravkar dodana, Auto Reset, VRAM budget).
// 0, ko ni zakasnjena nobena rezina (maxFraction 0, Delay 0) ali je v
// zgodovini en sam okvir ali nič. Za status monitorja ("effectiveDelay").
double EffectiveDelaySeconds( const History& history, double nowSeconds, float delay, Unit unit, double maxDelaySeconds,
                              float maxFraction );
}// namespace delay
