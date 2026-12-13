#include "DelayMath.h"
#include <algorithm>
#include <cmath>

namespace delay
{
Unit UnitFromIndex( int index )
{
	switch( index )
	{
	case 0:
		return Unit::Frames;
	case 2:
		return Unit::Beats;
	default:
		return Unit::Seconds;
	}
}

float SanitizeBpm( float bpm )
{
	if( !std::isfinite( bpm ) || bpm <= 0.0f )
		return kDefaultBpm;
	return std::min( std::max( bpm, kMinBpm ), kMaxBpm );
}

static float SanitizeFps( float fps )
{
	if( !std::isfinite( fps ) || fps <= 0.0f )
		return kDefaultFps;
	return std::min( std::max( fps, kMinFps ), kMaxFps );
}

static float SanitizeDelay( float delay )
{
	if( !std::isfinite( delay ) || delay < 0.0f )
		return 0.0f;
	return delay;
}

float StepFraction( int playPosition, int stepCount )
{
	if( stepCount < 2 || playPosition <= 0 )
		return 0.0f;
	if( playPosition >= stepCount - 1 )
		return 1.0f;
	return static_cast< float >( playPosition ) / static_cast< float >( stepCount - 1 );
}

double DelaySeconds( float delay, Unit unit, float bpm, float fps )
{
	const double d = SanitizeDelay( delay );
	switch( unit )
	{
	case Unit::Frames:
		return d / SanitizeFps( fps );
	case Unit::Beats:
		return d * 60.0 / SanitizeBpm( bpm );
	case Unit::Seconds:
	default:
		return d;
	}
}

int FramesNeeded( float delay, Unit unit, float bpm, float fps )
{
	const float d = SanitizeDelay( delay );
	if( d <= 0.0f )
		return 1;// no delay: the current frame, drawn live, is all there is
	double frames;
	if( unit == Unit::Frames )
		frames = std::ceil( static_cast< double >( d ) ) + 1.0;
	else
		frames = std::ceil( DelaySeconds( d, unit, bpm, fps ) * SanitizeFps( fps ) * 1.1 ) + 2.0;
	// Anything past ~16 M frames is already far beyond any budget; the clamp
	// only keeps the int conversion defined.
	return static_cast< int >( std::min( frames, 16.0e6 ) );
}

int FrameAge( float delayFrames, float fraction )
{
	const double v = static_cast< double >( SanitizeDelay( delayFrames ) ) *
	                 std::min( std::max( static_cast< double >( std::isfinite( fraction ) ? fraction : 0.0f ), 0.0 ), 1.0 );
	return static_cast< int >( std::min( std::floor( v + 0.5 ), 16.0e6 ) );
}

std::uint64_t FrameBytes( int width, int height )
{
	if( width <= 0 || height <= 0 )
		return 0;
	return static_cast< std::uint64_t >( width ) * static_cast< std::uint64_t >( height ) * kBytesPerPixel;
}

int BudgetFrames( int width, int height, std::uint64_t budgetBytes, int maxFramesTotal )
{
	const std::uint64_t perFrame = FrameBytes( width, height );
	if( perFrame == 0 || maxFramesTotal <= 0 )
		return 0;
	const std::uint64_t fit = budgetBytes / perFrame;
	return static_cast< int >( std::min< std::uint64_t >( fit, static_cast< std::uint64_t >( maxFramesTotal ) ) );
}

int NextChunkLayers( int chunkCount, int allocated, int needed, int budgetFrames, int maxLayersPerChunk )
{
	if( needed <= 1 || allocated >= needed || chunkCount >= kMaxChunks || maxLayersPerChunk <= 0 )
		return 0;
	const int room = budgetFrames - allocated;
	if( room <= 0 )
		return 0;
	// kFirstChunkSize << chunkCount, without overflowing for any chunkCount < kMaxChunks.
	long long size = static_cast< long long >( kFirstChunkSize ) << chunkCount;
	size           = std::min< long long >( size, maxLayersPerChunk );
	size           = std::min< long long >( size, room );
	return static_cast< int >( size );
}

bool LocateSlot( int slot, const std::vector< int >& chunkSizes, int& chunk, int& layer )
{
	if( slot < 0 )
		return false;
	int start = 0;
	for( size_t c = 0; c < chunkSizes.size(); ++c )
	{
		if( slot < start + chunkSizes[ c ] )
		{
			chunk = static_cast< int >( c );
			layer = slot - start;
			return true;
		}
		start += chunkSizes[ c ];
	}
	return false;
}

void HistorySize( int viewportWidth, int viewportHeight, float qualityPercent, int& outWidth, int& outHeight )
{
	float q = std::isfinite( qualityPercent ) ? qualityPercent : 100.0f;
	q       = std::min( std::max( q, kMinQualityPercent ), 100.0f ) / 100.0f;
	outWidth  = std::max( 1, static_cast< int >( std::lround( std::max( viewportWidth, 0 ) * q ) ) );
	outHeight = std::max( 1, static_cast< int >( std::lround( std::max( viewportHeight, 0 ) * q ) ) );
}

bool ShouldAutoReset( double lastCallSeconds, double nowSeconds, float minutes )
{
	if( lastCallSeconds < 0.0 )
		return false;
	const double threshold = static_cast< double >( std::isfinite( minutes ) ? std::max( minutes, 0.0f ) : 1.0f ) * 60.0;
	return nowSeconds - lastCallSeconds > threshold;
}

void FpsEstimator::Tick( double nowSeconds )
{
	if( last >= 0.0 )
	{
		const double dt = nowSeconds - last;
		if( dt > 0.0 && dt <= 1.0 )
			avgInterval = avgInterval * 0.9 + dt * 0.1;
	}
	last = nowSeconds;
}

float FpsEstimator::Fps() const
{
	return SanitizeFps( static_cast< float >( 1.0 / avgInterval ) );
}

void FpsEstimator::Reset()
{
	last        = -1.0;
	avgInterval = 1.0 / kDefaultFps;
}

void History::AddSlots( int first, int count )
{
	for( int i = 0; i < count; ++i )
		freeSlots.push_back( first + i );
	capacity += std::max( count, 0 );
}

int History::Push( double time )
{
	int slot;
	if( !freeSlots.empty() )
	{
		slot = freeSlots.front();
		freeSlots.pop_front();
	}
	else if( !entries.empty() )
	{
		slot = entries.back().slot;
		entries.pop_back();
	}
	else
	{
		return -1;
	}
	entries.push_front( Entry{ slot, time } );
	return slot;
}

void History::Clear()
{
	// Hand the slots back in ascending order so a cleared history refills
	// exactly like a fresh one.
	std::vector< int > all( freeSlots.begin(), freeSlots.end() );
	for( const Entry& e : entries )
		all.push_back( e.slot );
	std::sort( all.begin(), all.end() );
	entries.clear();
	freeSlots.assign( all.begin(), all.end() );
}

void History::Reset()
{
	entries.clear();
	freeSlots.clear();
	capacity = 0;
}

const History::Entry& History::AtAge( int age ) const
{
	const int clamped = std::min( std::max( age, 0 ), Size() - 1 );
	return entries[ static_cast< size_t >( clamped ) ];
}

int History::AgeForTime( double targetTime ) const
{
	if( entries.empty() )
		return 0;
	// entries are newest first, so times DEcrease with the index. Find the
	// first entry not newer than the target, then pick the nearer of it and
	// the one before.
	int lo = 0, hi = Size();
	while( lo < hi )
	{
		const int mid = ( lo + hi ) / 2;
		if( entries[ static_cast< size_t >( mid ) ].time > targetTime )
			lo = mid + 1;
		else
			hi = mid;
	}
	if( lo >= Size() )
		return Size() - 1;// older than anything held
	if( lo == 0 )
		return 0;
	const double newer = entries[ static_cast< size_t >( lo - 1 ) ].time - targetTime;
	const double older = targetTime - entries[ static_cast< size_t >( lo ) ].time;
	return older < newer ? lo : lo - 1;
}

std::vector< std::pair< int, int > > History::Migrate( int newCapacity )
{
	std::vector< std::pair< int, int > > copies;
	const int keep = std::min( Size(), std::max( newCapacity, 0 ) );
	entries.resize( static_cast< size_t >( keep ) );
	for( int i = 0; i < keep; ++i )
	{
		Entry& e = entries[ static_cast< size_t >( i ) ];
		copies.emplace_back( e.slot, i );
		e.slot = i;
	}
	freeSlots.clear();
	for( int s = keep; s < newCapacity; ++s )
		freeSlots.push_back( s );
	capacity = std::max( newCapacity, 0 );
	return copies;
}

double EffectiveDelaySeconds( const History& history, double nowSeconds, float delay, Unit unit, double maxDelaySeconds,
                              float maxFraction )
{
	if( history.Size() <= 1 || !( maxFraction > 0.0f ) )
		return 0.0;
	const float fraction = std::min( maxFraction, 1.0f );
	int         age      = unit == Unit::Frames ? FrameAge( delay, fraction )
	                                            : history.AgeForTime( nowSeconds - maxDelaySeconds * static_cast< double >( fraction ) );
	age     = std::min( age, history.Size() - 1 );
	if( age <= 0 )
		return 0.0;
	return std::max( 0.0, nowSeconds - history.AtAge( age ).time );
}
}// namespace delay
