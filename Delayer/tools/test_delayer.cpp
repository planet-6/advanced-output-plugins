// Unit tests for DelayMath -- the exact code DelayerPlugin runs on the CPU:
// step -> delay (Reverse, several steps, no step), Frames/Seconds/Beats
// conversion, the history ring (wrap, growth, clear, migrate, time lookup) and
// the VRAM budget / chunk plan. No GL, no Resolume. Run via tools/run_tests.sh.
#include "DelayMath.h"
#include <cmath>
#include <cstdio>
#include <limits>
#include <set>
#include <string>
#include <vector>

using namespace delay;

static int failures = 0;
static int checks   = 0;

#define CHECK( cond )                                                             \
	do                                                                            \
	{                                                                             \
		++checks;                                                                 \
		if( !( cond ) )                                                           \
		{                                                                         \
			std::printf( "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond );         \
			++failures;                                                           \
		}                                                                         \
	} while( 0 )

static bool Near( double a, double b, double eps = 1e-6 )
{
	return std::fabs( a - b ) <= eps;
}

// Steps as written in a sequence: names per step.
using Steps = std::vector< std::set< std::string > >;

static int Pos( const Steps& steps, const std::string& slice, bool reverse )
{
	return PlayPosition( static_cast< int >( steps.size() ), reverse, [ & ]( int s ) {
		return steps[ static_cast< size_t >( s ) ].count( slice ) != 0;
	} );
}

static void TestStepMapping()
{
	// 5 steps; B is in steps 1 and 3; Z is in none.
	const Steps steps = { { "A" }, { "B" }, { "C" }, { "D", "B" }, { "E" } };
	CHECK( Pos( steps, "A", false ) == 0 );
	CHECK( Pos( steps, "E", false ) == 4 );
	CHECK( Pos( steps, "B", false ) == 1 );// first containing step wins
	CHECK( Pos( steps, "Z", false ) == -1 );
	// Reverse = the reversed sequence {E},{D,B},{C},{B},{A}
	CHECK( Pos( steps, "E", true ) == 0 );
	CHECK( Pos( steps, "A", true ) == 4 );
	CHECK( Pos( steps, "B", true ) == 1 );// step 3 comes first when reversed
	CHECK( Pos( steps, "D", true ) == 1 );
	CHECK( Pos( steps, "C", true ) == 2 );
	CHECK( Pos( steps, "Z", true ) == -1 );

	// Fraction of the max delay: first 0, last 1, linear between.
	CHECK( Near( StepFraction( 0, 5 ), 0.0 ) );
	CHECK( Near( StepFraction( 1, 5 ), 0.25 ) );
	CHECK( Near( StepFraction( 2, 5 ), 0.5 ) );
	CHECK( Near( StepFraction( 4, 5 ), 1.0 ) );
	CHECK( Near( StepFraction( 9, 5 ), 1.0 ) );// clamped
	CHECK( Near( StepFraction( -1, 5 ), 0.0 ) );
	// One step (and the "All Slices" placeholder): nothing is delayed.
	CHECK( Near( StepFraction( 0, 1 ), 0.0 ) );
	CHECK( Near( StepFraction( 0, 0 ), 0.0 ) );
	// Two steps: first live, second fully delayed.
	CHECK( Near( StepFraction( 1, 2 ), 1.0 ) );

	// Reverse flips the fraction of a slice that is in exactly one step.
	for( const char* name : { "A", "C", "E" } )
		CHECK( Near( StepFraction( Pos( steps, name, true ), 5 ), 1.0 - StepFraction( Pos( steps, name, false ), 5 ) ) );

	// Empty sequence: nobody plays.
	CHECK( PlayPosition( 0, false, []( int ) { return true; } ) == -1 );
}

static void TestUnits()
{
	CHECK( UnitFromIndex( 0 ) == Unit::Frames );
	CHECK( UnitFromIndex( 1 ) == Unit::Seconds );
	CHECK( UnitFromIndex( 2 ) == Unit::Beats );
	CHECK( UnitFromIndex( 7 ) == Unit::Seconds );
	CHECK( UnitFromIndex( -1 ) == Unit::Seconds );

	// Seconds are seconds; Beats use the host BPM; Frames use the fps.
	CHECK( Near( DelaySeconds( 2.0f, Unit::Seconds, 120.0f, 60.0f ), 2.0 ) );
	CHECK( Near( DelaySeconds( 4.0f, Unit::Beats, 120.0f, 60.0f ), 2.0 ) );
	CHECK( Near( DelaySeconds( 1.0f, Unit::Beats, 90.0f, 60.0f ), 60.0 / 90.0 ) );
	CHECK( Near( DelaySeconds( 30.0f, Unit::Frames, 120.0f, 60.0f ), 0.5 ) );
	// A broken BPM never becomes an infinite or negative delay.
	CHECK( Near( SanitizeBpm( std::numeric_limits< float >::quiet_NaN() ), kDefaultBpm ) );
	CHECK( Near( SanitizeBpm( 0.0f ), kDefaultBpm ) );
	CHECK( Near( SanitizeBpm( -5.0f ), kDefaultBpm ) );
	CHECK( Near( SanitizeBpm( 0.25f ), kMinBpm ) );
	CHECK( Near( SanitizeBpm( 1e9f ), kMaxBpm ) );
	CHECK( Near( DelaySeconds( 1.0f, Unit::Beats, 0.0f, 60.0f ), 0.5 ) );
	CHECK( Near( DelaySeconds( -3.0f, Unit::Seconds, 120.0f, 60.0f ), 0.0 ) );
	CHECK( Near( DelaySeconds( std::numeric_limits< float >::infinity(), Unit::Seconds, 120.0f, 60.0f ), 0.0 ) );

	// Frames needed: Frames exact (delay + the current frame); time units with headroom.
	CHECK( FramesNeeded( 0.0f, Unit::Frames, 120.0f, 60.0f ) == 1 );
	CHECK( FramesNeeded( 0.0f, Unit::Seconds, 120.0f, 60.0f ) == 1 );
	CHECK( FramesNeeded( 10.0f, Unit::Frames, 120.0f, 60.0f ) == 11 );
	CHECK( FramesNeeded( 9.2f, Unit::Frames, 120.0f, 60.0f ) == 11 );
	CHECK( FramesNeeded( 1.0f, Unit::Seconds, 120.0f, 60.0f ) == 68 );// ceil(66) + 2
	CHECK( FramesNeeded( 2.0f, Unit::Beats, 120.0f, 60.0f ) == 68 );  // 2 beats @120 = 1 s
	CHECK( FramesNeeded( 1.0f, Unit::Seconds, 120.0f, 30.0f ) == 35 );// ceil(33) + 2
	CHECK( FramesNeeded( 1.0f, Unit::Seconds, 120.0f, 0.0f ) == 68 );  // bad fps -> 60

	// Frame ages, Frames unit: delay x fraction, rounded half up.
	CHECK( FrameAge( 12.0f, 0.0f ) == 0 );
	CHECK( FrameAge( 12.0f, 0.25f ) == 3 );
	CHECK( FrameAge( 12.0f, 1.0f ) == 12 );
	CHECK( FrameAge( 10.0f, 0.25f ) == 3 );// 2.5 -> 3
	CHECK( FrameAge( 10.0f, 0.24f ) == 2 );
	CHECK( FrameAge( 10.0f, 2.0f ) == 10 );// fraction clamped
	CHECK( FrameAge( -4.0f, 0.5f ) == 0 );
}

static void TestRing()
{
	// All slots up front: exactly a ring, frame n in slot n mod capacity.
	History h;
	CHECK( h.Push( 0.0 ) == -1 );// no slots, nothing recorded
	CHECK( h.Size() == 0 );
	h.AddSlots( 0, 4 );
	CHECK( h.Capacity() == 4 );
	for( int n = 0; n < 11; ++n )
	{
		const int slot = h.Push( n );
		CHECK( slot == n % 4 );
	}
	CHECK( h.Size() == 4 );
	// Newest is frame 10; age k = frame 10-k, in slot (10-k) mod 4.
	for( int age = 0; age < 4; ++age )
	{
		CHECK( h.AtAge( age ).slot == ( 10 - age ) % 4 );
		CHECK( Near( h.AtAge( age ).time, 10.0 - age ) );
	}
	// Older than held: clamped to the oldest frame.
	CHECK( Near( h.AtAge( 99 ).time, 7.0 ) );
	CHECK( Near( h.AtAge( -3 ).time, 10.0 ) );

	// Growth mid-stream keeps the order continuous: new slots are used before
	// anything is recycled.
	h.AddSlots( 4, 4 );
	CHECK( h.Capacity() == 8 );
	for( int n = 11; n < 15; ++n )
		CHECK( h.Push( n ) == 4 + ( n - 11 ) );
	CHECK( h.Size() == 8 );
	for( int age = 0; age < 8; ++age )
		CHECK( Near( h.AtAge( age ).time, 14.0 - age ) );
	CHECK( h.Push( 15 ) == ( 7 % 4 ) );// recycles frame 7's slot (3)
	CHECK( Near( h.AtAge( 7 ).time, 8.0 ) );
	{
		std::set< int > slots;
		for( int age = 0; age < h.Size(); ++age )
			slots.insert( h.AtAge( age ).slot );
		CHECK( static_cast< int >( slots.size() ) == 8 );// no slot used twice
	}

	// Time lookup: nearest capture time, ties to the newer frame.
	CHECK( h.AgeForTime( 15.0 ) == 0 );
	CHECK( h.AgeForTime( 99.0 ) == 0 );
	CHECK( h.AgeForTime( 12.0 ) == 3 );
	CHECK( h.AgeForTime( 12.4 ) == 3 );
	CHECK( h.AgeForTime( 12.6 ) == 2 );
	CHECK( h.AgeForTime( 12.5 ) == 2 );// tie -> newer
	CHECK( h.AgeForTime( 8.0 ) == 7 );
	CHECK( h.AgeForTime( -100.0 ) == 7 );// older than held -> oldest

	// Migrate to a smaller storage: newest kept, renumbered 0..k-1.
	{
		History m = h;
		const auto copies = m.Migrate( 3 );
		CHECK( copies.size() == 3 );
		CHECK( m.Capacity() == 3 && m.Size() == 3 );
		for( int age = 0; age < 3; ++age )
		{
			CHECK( copies[ static_cast< size_t >( age ) ].first == h.AtAge( age ).slot );
			CHECK( copies[ static_cast< size_t >( age ) ].second == age );
			CHECK( m.AtAge( age ).slot == age );
			CHECK( Near( m.AtAge( age ).time, h.AtAge( age ).time ) );
		}
		CHECK( m.Push( 16 ) == 2 );// full: recycles the oldest kept (slot 2)
	}
	// Migrate to a bigger storage: all kept, the rest free and used next.
	{
		History m = h;
		const auto copies = m.Migrate( 12 );
		CHECK( copies.size() == 8 );
		CHECK( m.Capacity() == 12 && m.Size() == 8 );
		CHECK( m.Push( 16 ) == 8 );
		CHECK( Near( m.AtAge( 8 ).time, 8.0 ) );
	}
	// Migrate to nothing (allocation failed): empty, Push refuses.
	{
		History m = h;
		CHECK( m.Migrate( 0 ).empty() );
		CHECK( m.Size() == 0 && m.Push( 1.0 ) == -1 );
	}

	// Clear (Auto Reset): no frames, every slot free, refills like a fresh ring.
	h.Clear();
	CHECK( h.Size() == 0 && h.Capacity() == 8 );
	CHECK( h.AgeForTime( 3.0 ) == 0 );
	for( int n = 0; n < 8; ++n )
		CHECK( h.Push( 100 + n ) == n );
	h.Reset();
	CHECK( h.Capacity() == 0 && h.Size() == 0 && h.Push( 1.0 ) == -1 );
}

static void TestVram()
{
	CHECK( FrameBytes( 1920, 1080 ) == 1920ull * 1080ull * 4ull );
	CHECK( FrameBytes( 0, 1080 ) == 0 );
	CHECK( FrameBytes( -5, 10 ) == 0 );
	// The reference's warning: 2 s of 3840x2160 @60 = 120 frames = ~4 GB.
	CHECK( FrameBytes( 3840, 2160 ) * 120ull > 3'900'000'000ull );
	// What fits in the 2 GiB budget:
	CHECK( BudgetFrames( 3840, 2160, kVramBudgetBytes, 1 << 20 ) == 64 );  // ~1.07 s @60
	CHECK( BudgetFrames( 1920, 1080, kVramBudgetBytes, 1 << 20 ) == 258 ); // ~4.3 s @60
	CHECK( BudgetFrames( 1440, 810, kVramBudgetBytes, 1 << 20 ) == 460 );  // 1080p @ Quality 75
	CHECK( BudgetFrames( 96, 54, kVramBudgetBytes, 20480 ) == 20480 );     // capped by layout
	CHECK( BudgetFrames( 0, 0, kVramBudgetBytes, 20480 ) == 0 );

	// Chunk plan: doubling, until the need is covered.
	{
		std::vector< int > sizes;
		int                allocated = 0;
		for( ;; )
		{
			const int n = NextChunkLayers( static_cast< int >( sizes.size() ), allocated, 100, 460, 2048 );
			if( n <= 0 )
				break;
			sizes.push_back( n );
			allocated += n;
		}
		CHECK( ( sizes == std::vector< int >{ 4, 8, 16, 32, 64 } ) );
		CHECK( allocated == 124 );
	}
	// ...capped by the budget: 4K needing 2 s @60 stops at 64 frames.
	{
		std::vector< int > sizes;
		int                allocated = 0;
		const int          budget    = BudgetFrames( 3840, 2160, kVramBudgetBytes, kMaxChunks * 2048 );
		for( ;; )
		{
			const int n = NextChunkLayers( static_cast< int >( sizes.size() ), allocated, 122, budget, 2048 );
			if( n <= 0 )
				break;
			sizes.push_back( n );
			allocated += n;
		}
		CHECK( ( sizes == std::vector< int >{ 4, 8, 16, 32, 4 } ) );
		CHECK( allocated == 64 );
		CHECK( FrameBytes( 3840, 2160 ) * static_cast< std::uint64_t >( allocated ) <= kVramBudgetBytes );
	}
	// ...capped per chunk by the GL layer limit, and at kMaxChunks chunks.
	CHECK( NextChunkLayers( 9, 1000, 100000, 100000, 256 ) == 256 );
	CHECK( NextChunkLayers( kMaxChunks, 1000, 100000, 100000, 2048 ) == 0 );
	CHECK( NextChunkLayers( 0, 0, 1, 460, 2048 ) == 0 );// no delay: no history
	CHECK( NextChunkLayers( 0, 0, 2, 460, 2048 ) == 4 );
	CHECK( NextChunkLayers( 3, 60, 60, 460, 2048 ) == 0 );// covered
	CHECK( NextChunkLayers( 0, 0, 50, 0, 2048 ) == 0 );   // nothing fits
	// Never more than the budget, whatever is asked.
	{
		int allocated = 0, chunks = 0;
		for( ;; )
		{
			const int n = NextChunkLayers( chunks, allocated, 1 << 30, 777, 2048 );
			if( n <= 0 )
				break;
			allocated += n;
			++chunks;
		}
		CHECK( allocated == 777 );
	}

	// Slot -> (chunk, layer).
	const std::vector< int > sizes = { 4, 8, 16 };
	int                      c = -1, l = -1;
	CHECK( LocateSlot( 0, sizes, c, l ) && c == 0 && l == 0 );
	CHECK( LocateSlot( 3, sizes, c, l ) && c == 0 && l == 3 );
	CHECK( LocateSlot( 4, sizes, c, l ) && c == 1 && l == 0 );
	CHECK( LocateSlot( 11, sizes, c, l ) && c == 1 && l == 7 );
	CHECK( LocateSlot( 12, sizes, c, l ) && c == 2 && l == 0 );
	CHECK( LocateSlot( 27, sizes, c, l ) && c == 2 && l == 15 );
	CHECK( !LocateSlot( 28, sizes, c, l ) );
	CHECK( !LocateSlot( -1, sizes, c, l ) );
}

static void TestResolutionAndTime()
{
	int w = 0, h = 0;
	HistorySize( 1920, 1080, 75.0f, w, h );
	CHECK( w == 1440 && h == 810 );
	HistorySize( 1920, 1080, 100.0f, w, h );
	CHECK( w == 1920 && h == 1080 );
	HistorySize( 1920, 1080, 50.0f, w, h );
	CHECK( w == 960 && h == 540 );
	HistorySize( 1920, 1080, 0.0f, w, h );// below 5 % behaves as 5 %
	CHECK( w == 96 && h == 54 );
	HistorySize( 1920, 1080, 250.0f, w, h );
	CHECK( w == 1920 && h == 1080 );
	HistorySize( 1920, 1080, std::numeric_limits< float >::quiet_NaN(), w, h );
	CHECK( w == 1920 && h == 1080 );
	HistorySize( 3, 1, 5.0f, w, h );// never 0
	CHECK( w == 1 && h == 1 );

	// Auto Reset: only after more than N minutes without a call.
	CHECK( !ShouldAutoReset( -1.0, 1e9, 1.0f ) );
	CHECK( !ShouldAutoReset( 10.0, 69.9, 1.0f ) );
	CHECK( ShouldAutoReset( 10.0, 70.1, 1.0f ) );
	CHECK( !ShouldAutoReset( 10.0, 10.0 + 59.0 * 60.0, 60.0f ) );
	CHECK( ShouldAutoReset( 10.0, 10.0 + 61.0 * 60.0, 60.0f ) );

	// Frame-rate estimate.
	FpsEstimator f;
	CHECK( Near( f.Fps(), kDefaultFps, 1e-3 ) );
	for( int i = 0; i < 200; ++i )
		f.Tick( i / 30.0 );
	CHECK( Near( f.Fps(), 30.0, 0.01 ) );
	f.Tick( 200 / 30.0 + 5.0 );// a pause is not a frame rate
	CHECK( Near( f.Fps(), 30.0, 0.01 ) );
	f.Tick( 200 / 30.0 + 5.0 );// zero interval ignored
	CHECK( Near( f.Fps(), 30.0, 0.01 ) );
	f.Reset();
	CHECK( Near( f.Fps(), kDefaultFps, 1e-3 ) );
}

// The whole CPU path for one slice, as DelayerPlugin does it: play position
// -> fraction -> age -> slot.
static void TestEndToEnd()
{
	const Steps steps = { { "S0" }, { "S1" }, { "S2" }, { "S3" } };
	History     h;
	h.AddSlots( 0, 32 );
	for( int n = 0; n <= 40; ++n )// frame 40 is the current one
		h.Push( n / 60.0 );
	const double now = 40 / 60.0;

	// Frames, Delay 12: S0 live, S1 4 back, S2 8 back, S3 12 back.
	for( int k = 0; k < 4; ++k )
	{
		const int age = FrameAge( 12.0f, StepFraction( Pos( steps, "S" + std::to_string( k ), false ), 4 ) );
		CHECK( age == 4 * k );
		CHECK( Near( h.AtAge( age ).time * 60.0, 40.0 - 4 * k, 1e-6 ) );
		const int ageRev = FrameAge( 12.0f, StepFraction( Pos( steps, "S" + std::to_string( k ), true ), 4 ) );
		CHECK( ageRev == 12 - 4 * k );
	}
	// Seconds, Delay 0.3 s = 18 frames @60: S1 6 back, S2 12, S3 18.
	for( int k = 0; k < 4; ++k )
	{
		const double target = now - DelaySeconds( 0.3f, Unit::Seconds, 120.0f, 60.0f ) * StepFraction( k, 4 );
		CHECK( h.AgeForTime( target ) == 6 * k );
	}
	// Beats, Delay 1 beat @ 100 BPM = 0.6 s = 36 frames, more than held (32):
	// the last step clamps to the oldest frame.
	{
		const double target = now - DelaySeconds( 1.0f, Unit::Beats, 100.0f, 60.0f ) * StepFraction( 3, 4 );
		CHECK( h.AgeForTime( target ) == 31 );
		const double target2 = now - DelaySeconds( 1.0f, Unit::Beats, 100.0f, 60.0f ) * StepFraction( 1, 4 );
		CHECK( h.AgeForTime( target2 ) == 12 );
	}
}

// Status "effectiveDelay": zakasnitev, ki jo najgloblji korak res kaže, ne
// zahtevana. Ista zgodovina kot v TestEndToEnd: 32 okvirjev pri 60 fps.
static void TestEffectiveDelay()
{
	History h;
	CHECK( EffectiveDelaySeconds( h, 0.0, 12.0f, Unit::Frames, 0.2, 1.0f ) == 0.0 );// prazna
	h.AddSlots( 0, 32 );
	h.Push( 0.0 );
	CHECK( EffectiveDelaySeconds( h, 0.0, 12.0f, Unit::Frames, 0.2, 1.0f ) == 0.0 );// en okvir
	for( int n = 1; n <= 40; ++n )
		h.Push( n / 60.0 );
	const double now = 40 / 60.0;
	// Dovolj zgodovine: enako zahtevani.
	CHECK( Near( EffectiveDelaySeconds( h, now, 12.0f, Unit::Frames, 12.0 / 60.0, 1.0f ), 12.0 / 60.0 ) );
	CHECK( Near( EffectiveDelaySeconds( h, now, 0.3f, Unit::Seconds, 0.3, 1.0f ), 0.3 ) );
	// Premalo zgodovine (31 okvirjev nazaj): omejeno na najstarejši okvir.
	CHECK( Near( EffectiveDelaySeconds( h, now, 50.0f, Unit::Frames, 50.0 / 60.0, 1.0f ), 31.0 / 60.0 ) );
	CHECK( Near( EffectiveDelaySeconds( h, now, 1.0f, Unit::Beats, DelaySeconds( 1.0f, Unit::Beats, 100.0f, 60.0f ), 1.0f ), 31.0 / 60.0 ) );
	// Delay 0: nič zakasnjeno.
	CHECK( EffectiveDelaySeconds( h, now, 0.0f, Unit::Frames, 0.0, 1.0f ) == 0.0 );
	CHECK( EffectiveDelaySeconds( h, now, 0.0f, Unit::Seconds, 0.0, 1.0f ) == 0.0 );
	// Brez sekvence ali en sam korak: StepFraction je 0, vse rezine kažejo
	// živo sliko, zato 0 ne glede na Delay (prej je poročalo polno zakasnitev).
	const float noSequence = StepFraction( 0, 1 );
	CHECK( noSequence == 0.0f );
	CHECK( EffectiveDelaySeconds( h, now, 12.0f, Unit::Frames, 12.0 / 60.0, noSequence ) == 0.0 );
	CHECK( EffectiveDelaySeconds( h, now, 0.3f, Unit::Seconds, 0.3, noSequence ) == 0.0 );
	// Najgloblja uporabljena rezina na polovici (zadnji korak prazen): pol.
	CHECK( Near( EffectiveDelaySeconds( h, now, 12.0f, Unit::Frames, 12.0 / 60.0, 0.5f ), 6.0 / 60.0 ) );
	CHECK( Near( EffectiveDelaySeconds( h, now, 0.3f, Unit::Seconds, 0.3, 0.5f ), 0.15 ) );
}

int main()
{
	TestStepMapping();
	TestUnits();
	TestRing();
	TestVram();
	TestResolutionAndTime();
	TestEndToEnd();
	TestEffectiveDelay();
	std::printf( "%d checks, %d failure(s)\n", checks, failures );
	return failures ? 1 : 0;
}
