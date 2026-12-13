// Chaser Sequence Editor -- vanilla JS, no build step/npm.
//
// Two files, and the split is the whole design:
//
//   ChaserProjects.json   this editor's own file. Several named projects,
//                         each with its own snapshot of the slice layout,
//                         its own hand-built sequences and its own
//                         hidden-slice list. The plugins never read it.
//
//   ChaserSequences.json  the plugins' file, in exactly the shape it has
//                         always had. Written from whichever project is
//                         active, with the generated pattern sequences
//                         merged in.
//
// Nothing in the FFGL plugins changed for any of this: their JSON parser
// already skips object keys it doesn't recognise, so the "generated" tag
// rides along invisibly.

const state = {
	// [{ name, source, slices, capturedAt, capturedMtime, sequences, hiddenSlices }]
	//   source        "" = Resolume's live Advanced Output; otherwise the
	//                 file name of a saved screen setup preset. Binding a
	//                 project to a saved setup is what lets you edit it
	//                 without loading it in Arena first.
	//   slices        snapshot of this project's layout, pulled from `source`
	//   sequences     ONLY the hand-built ones -- see PRESETS
	//   hiddenSlices  slice names switched off in the sidebar. Persisted to
	//                 the plugins' file, which drop them entirely: never
	//                 lit, and excluded from the hit test so an overlapping
	//                 slice underneath can be reached instead.
	projects: [],
	activeIndex: 0,
	// [{ id, name, path, mtime }] -- live output first, then saved presets
	sources: [],
	currentSequenceIndex: 0,
	currentStep: 0,
	playing: false,
	playTimer: null,
	// 'sequences' | 'factory' | 'directions' | 'envelopes' | 'pixelmap', the mode rail on
	// the left. All read the same project and the same state file; only the
	// canvas's job, the right panel and the bottom bar differ. Keeping one
	// window means one copy of the layout and one state file -- the reference
	// product's modes are likewise entries in its own left menu.
	mode: 'sequences',
	// Slice names selected in pixelmap mode. Empty means "editing the values
	// every slice falls back to", not "nothing to edit".
	selection: [],
	lasso: null,
	// mtime of Resolume's AdvancedOutput.xml as of this project's last
	// capture, vs. what's on disk now -- the difference is what lights the
	// dot on the Refresh button.
	capturedMtime: 0,
	liveMtime: 0,
	// 'live' | 'hold' -- see "Live / Hold" below. Persisted in
	// ChaserProjects.json, not localStorage: it describes the files on disk
	// (whether the plugins' files lag the editor's), so it must read the same
	// in the app and in any browser, and survive a relaunch with them.
	pluginMode: 'live',
	// The project ChaserSequences.json holds right now, as last reported by
	// the server. Differs from the open project only in Hold.
	publishedProject: '',
	// Plugin files that differ from what Publish would write, as reported by
	// the server after every save. Empty = nothing held back.
	pending: [],
	// Envelopes are GLOBAL -- one list for every project, top level of
	// ChaserProjects.json -- and part of the document (undo covers them).
	// See envelopes.js.
	envelopes: [],
	// The view the slice list, the canvas and the Factory work in: '' = All
	// (every slice minus hiddenSlices), otherwise the name of one of the
	// project's `views`. Navigation, not document: never undone, never saved,
	// back to All on a project switch.
	activeView: '',
	// Delovni pogled (leca v kotu platna) in pogled, ki ga urejas na strani
	// Views, sta locena: urejanje drugega pogleda ne sme zamenjati pogleda,
	// v katerem delas sekvence. activeView je tisti od obeh, ki velja zdaj.
	lensView: '',
	pageView: '',
};

const canvas = document.getElementById( 'stageCanvas' );
const ctx = canvas.getContext( '2d' );
let transform = { scale: 1, offsetX: 0, offsetY: 0 };

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

function project()
{
	return state.projects[ state.activeIndex ] || null;
}

function projectSlices()
{
	const p = project();
	return p ? p.slices : [];
}

function projectSequences()
{
	const p = project();
	return p ? p.sequences : [];
}

function currentSequence()
{
	return projectSequences()[ state.currentSequenceIndex ] || null;
}

// The optional `forProject` on these is what lets the generated patterns be
// rebuilt for EVERY project on save, not just the one that happens to be open
// -- each project gets its own ChaserSequences file for the plugins' Project
// dropdown.
//
// Views: WITH `forProject` these always mean the implicit All view (every
// slice minus hiddenSlices) -- that is what the plugins' generated block is
// built from, and it must not change because someone is looking at a custom
// view in the editor. WITHOUT it they mean the active project in the ACTIVE
// view, where a custom view's `slices` is the list of what is visible.
// Pixelmap ignores views (always All): it draws the whole wall's test cards,
// and its exported PNG must not depend on what the slice list is showing.
function activeViewObject()
{
	// Directions too: a direction belongs to the slice NAME, the same in
	// every view, and the plugins drop only what is hidden in All.
	if( state.mode === 'directions' )
		return null;
	const p = project();
	if( !p )
		return null;
	// Pixelmap ima svoj pogled, shranjen v projektu (pixelmap.sliceView), ker
	// odloca, kaj je na izvozenem PNG-ju; prazen = All = izvoz kot doslej.
	const name = state.mode === 'pixelmap' ? pixelmapViewName( p ) : state.activeView;
	if( !name )
		return null;
	return p.views.find( v => v.name === name ) || null;
}

// Samo bere: pixelmapState() bi ob tem pripel privzete kljuce v dokument.
function pixelmapViewName( p )
{
	const pm = p && p.pixelmap;
	return pm && typeof pm.sliceView === 'string' ? pm.sliceView : '';
}

function isHiddenName( name, forProject )
{
	if( forProject )
		return forProject.hiddenSlices.indexOf( name ) >= 0;
	const p = project();
	if( !p )
		return false;
	const view = activeViewObject();
	if( view )
		return view.slices.indexOf( name ) < 0;
	return p.hiddenSlices.indexOf( name ) >= 0;
}

function isHidden( s, forProject )
{
	return isHiddenName( s.sliceName, forProject );
}

function ensureStepArray( seq, stepIndex )
{
	while( seq.steps.length <= stepIndex )
		seq.steps.push( [] );
}

// ---------------------------------------------------------------------------
// Generated pattern sequences
//
// The reference product's PINGPONG / ODD-EVEN / CENTER OUT / RND buttons are
// not plugin features -- they are just *sequence names*. Here they are
// maintained automatically: recomputed from the visible slices on every save,
// written into the plugins' file, and deliberately NOT listed in this editor.
// You pick them in Resolume's own Sequence dropdown; this window is only for
// the ones you build yourself.
//
// Deliberately ordering-based, never grid-based. Sorting slices by centre X,
// centre Y, distance-from-centre or at random covers every pattern below, and
// avoids auto-clustering an irregular wall of differently sized panels into
// rows/columns -- the one part that would be fragile here. Row/column sweeps
// are the only thing that would need a grid, and they're out of scope.
// ---------------------------------------------------------------------------

function sliceCentre( s )
{
	// Use the real (possibly rotated) polygon centroid, not the bounding-box
	// middle -- these quads can be genuinely rotated.
	return polygonCentroid( s.vertices );
}

function visibleSlices( forProject )
{
	// Hidden slices must never end up in a generated sequence -- excluding
	// them is the entire point of hiding.
	const slices = forProject ? forProject.slices : projectSlices();
	return slices.filter( s => !isHidden( s, forProject ) );
}

function wallCentre( slices )
{
	// Mean of the slice centres rather than the bounding-box middle, so one
	// far-flung slice can't drag the perceived "middle" of the wall away
	// from where the mass of the panels actually is.
	let cx = 0, cy = 0;
	for( const s of slices )
	{
		const [ x, y ] = sliceCentre( s );
		cx += x;
		cy += y;
	}
	return [ cx / slices.length, cy / slices.length ];
}

function typicalSliceSize( slices )
{
	const sizes = slices.map( s => Math.min( s.maxX - s.minX, s.maxY - s.minY ) );
	sizes.sort( ( a, b ) => a - b );
	return sizes[ Math.floor( sizes.length / 2 ) ] || 1;
}

// RND is regenerated on every save, so it must not actually be random or it
// would reshuffle under your feet mid-show every time you touch anything.
// Seeding from the slice names makes it arbitrary but *stable*: same wall ->
// same shuffle, and it only changes when the slice set itself does.
function hashString( str )
{
	let h = 2166136261;
	for( let i = 0; i < str.length; ++i )
	{
		h ^= str.charCodeAt( i );
		h = Math.imul( h, 16777619 );
	}
	return h >>> 0;
}

function seededRandom( seed )
{
	let a = seed >>> 0;
	return function()
	{
		a = ( a + 0x6D2B79F5 ) >>> 0;
		let t = Math.imul( a ^ ( a >>> 15 ), 1 | a );
		t = ( t + Math.imul( t ^ ( t >>> 7 ), 61 | t ) ) ^ t;
		return ( ( t ^ ( t >>> 14 ) ) >>> 0 ) / 4294967296;
	};
}

// Builds steps from an ordering of the visible slices.
//   orderKey 'x' | 'y' | 'centre' | 'random'
//   reverse  flips the direction
//   block    how many slices light per step (default 1)
//   modulo   0 = one step per block; N = exactly N steps, with the slice at
//            ordered index i landing in step i % N -- this is what makes
//            odd/even and other "repeat every N" patterns
//   mirror   also lights each slice's counterpart mirrored across the wall
//            centre, for symmetric looks
function buildSteps( { orderKey = 'x', reverse = false, block = 1, modulo = 0, mirror = false } = {}, forProject )
{
	const slices = visibleSlices( forProject );
	if( slices.length === 0 )
		return [ [] ];

	const [ wx, wy ] = wallCentre( slices );
	const rng = seededRandom( hashString( slices.map( s => s.sliceName ).join( ' ' ) ) );

	const keyed = slices.map( s => {
		const [ cx, cy ] = sliceCentre( s );
		let key;
		if( orderKey === 'y' )
			key = cy;
		else if( orderKey === 'centre' )
			key = Math.hypot( cx - wx, cy - wy );
		else if( orderKey === 'random' )
			key = rng();
		else
			key = cx;
		return { s, cx, cy, key };
	} );

	keyed.sort( ( a, b ) => a.key - b.key );
	if( reverse )
		keyed.reverse();

	const blockSize = Math.max( 1, block );
	let steps;

	if( modulo > 0 )
	{
		steps = Array.from( { length: modulo }, () => [] );
		keyed.forEach( ( entry, i ) => {
			steps[ Math.floor( i / blockSize ) % modulo ].push( entry.s.sliceName );
		} );
	}
	else
	{
		steps = [];
		for( let i = 0; i < keyed.length; i += blockSize )
			steps.push( keyed.slice( i, i + blockSize ).map( e => e.s.sliceName ) );
	}

	if( mirror )
	{
		const tolerance = typicalSliceSize( slices ) * 0.5;
		for( const step of steps )
		{
			const extra = [];
			for( const name of step )
			{
				const entry = keyed.find( e => e.s.sliceName === name );
				if( !entry )
					continue;
				const mx = 2 * wx - entry.cx;
				const my = 2 * wy - entry.cy;
				// Nearest slice to the mirrored point, but only if it is
				// genuinely close -- better to add nothing than the wrong slice.
				let best = null, bestDist = Infinity;
				for( const cand of keyed )
				{
					const d = Math.hypot( cand.cx - mx, cand.cy - my );
					if( d < bestDist )
					{
						bestDist = d;
						best = cand;
					}
				}
				if( best && bestDist <= tolerance && !step.includes( best.s.sliceName ) )
					extra.push( best.s.sliceName );
			}
			for( const name of extra )
				if( !step.includes( name ) )
					step.push( name );
		}
	}

	return steps.length > 0 ? steps : [ [] ];
}

// Repeats the leading filled steps across `totalSteps`.
//   pingPong false -> 1-2-3-4-1-2-3-4...
//   pingPong true  -> 1-2-3-4-5-4-3-2-1-2-3-4-5-4-3-2  (the reference
//                     product's documented example for 5 filled / 16 total)
function repeatSteps( sourceSteps, totalSteps, pingPong )
{
	const n = sourceSteps.length;
	if( n === 0 )
		return Array.from( { length: totalSteps }, () => [] );

	const out = [];
	for( let i = 0; i < totalSteps; ++i )
	{
		let src;
		if( !pingPong || n <= 1 )
		{
			src = i % n;// n <= 1 has no ping-pong period; plain repeat avoids /0
		}
		else
		{
			const period = 2 * n - 2;
			const p = i % period;
			src = p < n ? p : period - p;
		}
		out.push( sourceSteps[ src ].slice() );
	}
	return out;
}

const PRESETS = [
	{ name: 'L-R', build: ( p ) => buildSteps( { orderKey: 'x' }, p ) },
	{ name: 'R-L', build: ( p ) => buildSteps( { orderKey: 'x', reverse: true }, p ) },
	{ name: 'T-B', build: ( p ) => buildSteps( { orderKey: 'y' }, p ) },
	{ name: 'B-T', build: ( p ) => buildSteps( { orderKey: 'y', reverse: true }, p ) },
	{
		name: 'PINGPONG',
		build: ( p ) => {
			const base = buildSteps( { orderKey: 'x' }, p );
			// One full there-and-back cycle, with no duplicated step at the
			// seam, so it loops cleanly when Step wraps around.
			return repeatSteps( base, Math.max( 1, 2 * base.length - 2 ), true );
		},
	},
	{ name: 'ODD-EVEN', build: ( p ) => buildSteps( { orderKey: 'x', modulo: 2 }, p ) },
	{ name: 'CENTER OUT', build: ( p ) => buildSteps( { orderKey: 'centre' }, p ) },
	{ name: 'RND', build: ( p ) => buildSteps( { orderKey: 'random' }, p ) },
];

const PRESET_NAMES = new Set( PRESETS.map( p => p.name ) );

// The generated block is written FIRST and always has the same length, so its
// indices never move. A Chaser instance in Resolume pointing at "PINGPONG"
// keeps pointing at it no matter how many sequences you add or delete here.
//
// `forProject` defaults to the active project. It is a parameter because every
// project's payload is now written to its own file as well -- see
// allProjectPayloads().
function pluginPayload( forProject )
{
	const p = forProject || project();
	if( !p )
		return { sequences: [], hiddenSlices: [] };

	const generated = PRESETS.map( preset => ( {
		name: preset.name,
		steps: preset.build( p ),
		generated: true,
	} ) );

	const authored = p.sequences.map( s => ( { name: s.name, steps: s.steps } ) );

	// Custom views: the slices VISIBLE in each, which is exactly how the
	// editor stores them. The implicit All is not written; it is the plugins'
	// entry 0 and means "every slice minus hiddenSlices". `envelopes` are
	// global and merged in by server.py (see pluginEnvelopesPayload()).
	const out = {
		sequences: generated.concat( authored ),
		hiddenSlices: p.hiddenSlices.slice(),
		views: ( p.views || [] ).map( v => ( { name: v.name, slices: v.slices.slice() } ) ),
	};
	// Per-slice Wiper / Outliner directions (directions.js), only the
	// non-auto ones. Absent rather than empty when there are none, so a
	// project that never set one writes exactly the file it always wrote.
	const directions = directionsPayload( p );
	if( directions )
		out.directions = directions;
	return out;
}

// Plugini od 2026-12-08 nimajo vec izbire projekta (kot Hybrid Chaser): vsi
// igrajo ChaserSequences.json, tj. projekt, ki je odprt tukaj. Prazen seznam
// pove strezniku, da pobrise stare "ChaserSequences - <ime>.json", ki jih nihce
// vec ne bere.
function allProjectPayloads()
{
	return [];
}


// ---------------------------------------------------------------------------
// Position anchors
//
// A hand-built sequence is authored by clicking shapes on a picture of the
// wall: what you are drawing is a *movement across that wall*, and the slice
// names are an implementation detail you never think about. So every step
// also records WHERE on the wall each of its slices was when you clicked it,
// and those anchors are what a layout change re-resolves against.
//
// Without this, moving slices in Arena left hand-built sequences chasing the
// same names to their new places -- the generated patterns recomputed and the
// user's own sequences visibly did not, which is exactly the complaint.
//
// Anchors are normalised to the wall's bounding box, not stored in raw
// composition pixels: that way nudging one slice remaps only around that
// slice, while moving or rescaling the whole wall as a unit changes nothing
// at all.
// ---------------------------------------------------------------------------

function layoutBounds( slices )
{
	if( slices.length === 0 )
		return { minX: 0, minY: 0, w: 1, h: 1 };
	const minX = Math.min( ...slices.map( s => s.minX ) );
	const minY = Math.min( ...slices.map( s => s.minY ) );
	const maxX = Math.max( ...slices.map( s => s.maxX ) );
	const maxY = Math.max( ...slices.map( s => s.maxY ) );
	return { minX, minY, w: Math.max( 1e-6, maxX - minX ), h: Math.max( 1e-6, maxY - minY ) };
}

function normalisedCentre( s, bounds )
{
	const [ cx, cy ] = sliceCentre( s );
	return [ ( cx - bounds.minX ) / bounds.w, ( cy - bounds.minY ) / bounds.h ];
}

// Re-derives a sequence's anchors from the layout as it is right now. Called
// after every edit to its steps, so the anchors always describe the wall the
// user was actually looking at when they authored it.
function captureAnchors( seq )
{
	const slices = projectSlices();
	const bounds = layoutBounds( slices );
	const byName = new Map( slices.map( s => [ s.sliceName, s ] ) );

	seq.anchors = seq.steps.map( step =>
		step.map( name => {
			const s = byName.get( name );
			return s ? normalisedCentre( s, bounds ) : null;
		} )
	);
}

// Greedy nearest-match, and unique *within a step*: two anchors in the same
// step must never collapse onto one slice, or a 3-slice step would silently
// become a 1-slice step.
function resolveStepFromAnchors( anchors, slices, bounds )
{
	const used = new Set();
	const out = [];

	// Closest pairs first, so an anchor sitting almost exactly on a slice
	// wins it before a vaguer one can take it.
	const pairs = [];
	anchors.forEach( ( anchor, ai ) => {
		if( !anchor )
			return;
		slices.forEach( ( s, si ) => {
			const [ nx, ny ] = normalisedCentre( s, bounds );
			pairs.push( { ai, si, d: Math.hypot( nx - anchor[ 0 ], ny - anchor[ 1 ] ) } );
		} );
	} );
	pairs.sort( ( a, b ) => a.d - b.d );

	const takenAnchors = new Set();
	for( const pair of pairs )
	{
		if( takenAnchors.has( pair.ai ) || used.has( pair.si ) )
			continue;
		takenAnchors.add( pair.ai );
		used.add( pair.si );
		out.push( { ai: pair.ai, name: slices[ pair.si ].sliceName } );
	}

	// Keep the click order the user built, not the distance order.
	out.sort( ( a, b ) => a.ai - b.ai );
	return out.map( e => e.name );
}

// True when a slice that exists in both layouts sits somewhere meaningfully
// different. Pure renames/additions/removals alone don't count -- only actual
// movement, since that is the only thing anchors can fix.
function layoutPositionsMoved( oldSlices, newSlices )
{
	const oldBounds = layoutBounds( oldSlices );
	const newBounds = layoutBounds( newSlices );
	const newByName = new Map( newSlices.map( s => [ s.sliceName, s ] ) );

	for( const o of oldSlices )
	{
		const n = newByName.get( o.sliceName );
		if( !n )
			continue;
		const [ ox, oy ] = normalisedCentre( o, oldBounds );
		const [ nx, ny ] = normalisedCentre( n, newBounds );
		if( Math.hypot( nx - ox, ny - oy ) > 0.005 )
			return true;
	}
	return false;
}

// Rewrites every hand-built sequence so it keeps the same movement across the
// wall. Returns how many actually changed, for an honest summary -- claiming
// "remapped 4 sequences" when nothing moved would be noise.
function remapSequencesToLayout()
{
	const p = project();
	if( !p )
		return 0;

	const slices = projectSlices();
	if( slices.length === 0 )
		return 0;
	const bounds = layoutBounds( slices );

	let changed = 0;
	for( const seq of p.sequences )
	{
		// Authored before positions were recorded: there is no picture of the
		// old wall to resolve against, so the honest thing is to adopt the
		// wall as it is now. That leaves the steps alone but makes every
		// FUTURE move remap this sequence like all the others.
		if( !Array.isArray( seq.anchors ) )
		{
			captureAnchors( seq );
			continue;
		}

		const before = JSON.stringify( seq.steps );
		seq.steps = seq.steps.map( ( step, i ) => {
			const anchors = seq.anchors[ i ];
			if( !Array.isArray( anchors ) || anchors.length === 0 )
				return step.slice();
			return resolveStepFromAnchors( anchors, slices, bounds );
		} );
		if( JSON.stringify( seq.steps ) !== before )
			++changed;

		// Re-anchor against the layout we just resolved into, so the next
		// move remaps from here rather than from a stale picture.
		captureAnchors( seq );
	}
	return changed;
}

// ---------------------------------------------------------------------------
// Load / save
// ---------------------------------------------------------------------------

function newProject( name, slices )
{
	return {
		name,
		source: '',
		slices: slices || [],
		// The composition's own size, needed as the canvas size for the Input
		// pixelmap. /api/slices has always returned it; it simply used to be
		// thrown away here.
		compWidth: 0,
		compHeight: 0,
		capturedAt: new Date().toISOString(),
		capturedMtime: 0,
		sequences: [],
		hiddenSlices: [],
		views: [],
		// Per-slice Wiper / Outliner directions, by slice name, non-auto
		// only -- the plugins' own shape (see directions.js).
		directions: [],
		pixelmap: newPixelmapState(),
	};
}

async function fetchSourceSlices( sourceId )
{
	const res = await fetch( '/api/slices?source=' + encodeURIComponent( sourceId || '' ) );
	const data = await res.json();
	return {
		slices: data.slices || [],
		mtime: data.mtime || 0,
		path: data.path || '',
		compWidth: data.compWidth || 0,
		compHeight: data.compHeight || 0,
	};
}

async function fetchSources()
{
	try
	{
		const res = await fetch( '/api/screensetups' );
		const data = await res.json();
		state.sources = Array.isArray( data.sources ) ? data.sources : [];
	}
	catch ( e )
	{
		state.sources = [ { id: '', name: 'Resolume (live)' } ];
	}
}

function sourceName( id )
{
	const hit = state.sources.find( s => s.id === ( id || '' ) );
	if( hit )
		return hit.name;
	// A preset the project points at that has since been deleted or renamed.
	return id ? `${ id.replace( /\.xml$/i, '' ) } (missing)` : 'Resolume (live)';
}

async function loadState()
{
	const res = await fetch( '/api/state' );
	const data = await res.json();
	state.liveMtime = data.screensetupMtime || 0;
	// Server je nasel pokvarjen ChaserProjects.json in ga preimenoval v
	// kopijo. Spodnja migracija iz ChaserSequences.json je samo zasilna
	// obnova, NE prvi zagon: init() zato glasno opozori in ne shrani sam.
	projectsCorrupt = data.projectsCorrupt && typeof data.projectsCorrupt === 'object' ? data.projectsCorrupt : null;
	// Zasilno stanje: nakljucen zeton te seje gre z vsakim shranjevanjem.
	// Server ga vpise v datoteko, ki jo ustvari, in zavrne (409) shranjevanje
	// cez veljavno datoteko brez tega zetona -- tisto je uporabnik medtem
	// vrnil (popravil, prenesel iz iCloud), in "Default" je ne sme prepisati.
	emergencyToken = projectsCorrupt ? `${ Date.now().toString( 36 ) }-${ Math.random().toString( 36 ).slice( 2 ) }` : '';
	state.sources = Array.isArray( data.sources ) ? data.sources : [ { id: '', name: 'Resolume (live)' } ];

	if( data.projects && Array.isArray( data.projects.projects ) && data.projects.projects.length > 0 )
	{
		state.projects = data.projects.projects.map( p => ( {
			name: String( p.name || 'Project' ),
			source: typeof p.source === 'string' ? p.source : '',
			slices: Array.isArray( p.slices ) ? p.slices : [],
			compWidth: typeof p.compWidth === 'number' ? p.compWidth : 0,
			compHeight: typeof p.compHeight === 'number' ? p.compHeight : 0,
			capturedAt: p.capturedAt || '',
			capturedMtime: typeof p.capturedMtime === 'number' ? p.capturedMtime : 0,
			sequences: Array.isArray( p.sequences ) ? p.sequences : [],
			hiddenSlices: Array.isArray( p.hiddenSlices ) ? p.hiddenSlices : [],
			views: normaliseViews( p.views ),
			// Absent on projects saved before Directions -> every slice Auto.
			directions: normaliseDirections( p.directions ),
			// Projects saved before pixelmaps existed have no settings; a null
			// here is picked up lazily by pixelmapState() rather than needing a
			// migration pass.
			pixelmap: p.pixelmap && typeof p.pixelmap === 'object' ? p.pixelmap : newPixelmapState(),
		} ) );
		const wanted = state.projects.findIndex( p => p.name === data.projects.activeProject );
		state.activeIndex = wanted >= 0 ? wanted : 0;
		// Absent on files from before envelopes -> the starter curves.
		state.envelopes = loadEnvelopes( data.projects.envelopes );
		// A stored Factory is made safe to generate from (unknown values fall
		// back to defaults); sequences without one stay hand-built.
		for( const p of state.projects )
			for( const seq of p.sequences )
				if( seq && seq.factory )
					seq.factory = normaliseFactory( seq.factory );
		// Absent on files written before Hold existed -> Live, i.e. exactly
		// the old behaviour.
		state.pluginMode = data.projects.pluginMode === 'hold' ? 'hold' : 'live';
		state.publishedProject = typeof data.projects.publishedProject === 'string'
			? data.projects.publishedProject
			: String( data.projects.activeProject || '' );
		return;
	}

	// First run: migrate whatever is already in ChaserSequences.json into a
	// first project, so no existing work is left stranded. The generated
	// pattern names are dropped -- they come back automatically -- but every
	// hand-built sequence is carried over untouched.
	const legacy = data.legacy || {};
	const legacySequences = Array.isArray( legacy.sequences ) ? legacy.sequences : [];
	const authored = legacySequences
		.filter( s => !s.generated && !PRESET_NAMES.has( s.name ) )
		.map( s => ( { name: String( s.name ), steps: Array.isArray( s.steps ) ? s.steps : [ [] ] } ) );

	const live = await fetchSourceSlices( '' );
	const p = newProject( 'Default', live.slices );
	p.capturedMtime = live.mtime;
	p.compWidth = live.compWidth;
	p.compHeight = live.compHeight;
	p.sequences = authored;
	p.hiddenSlices = Array.isArray( legacy.hiddenSlices ) ? legacy.hiddenSlices : [];
	state.envelopes = loadEnvelopes( undefined );
	state.projects = [ p ];
	state.activeIndex = 0;
	state.liveMtime = live.mtime;
}

let saveTimer = null;
// True from the moment an edit is made until a save that includes it has
// been acknowledged by the server. It is what the pagehide flush looks at:
// "a save is scheduled" alone would miss an edit whose save was already in
// flight (or had failed) when the window went away.
let unsavedChanges = false;
function scheduleSave()
{
	noteUndoableChange();
	unsavedChanges = true;
	clearTimeout( saveTimer );
	saveTimer = setTimeout( saveState, 300 );
}

// Set only once loadState() has completed. Everything that writes to disk is
// gated on it -- see saveState().
let stateLoaded = false;

// {kind, backup, reason} ko je bilo z ChaserProjects.json ob nalaganju kaj
// narobe, sicer null. kind: "corrupt" (server ga je ohranil kot
// "<ime>.corrupt-<cas>"), "renameFailed" (pokvarjen, preimenovanje ni uspelo)
// ali "unreadable" (obstaja, a ga ni mogoce prebrati). V zadnjih dveh primerih
// server zavrne vsako shranjevanje (409), zato se nic ne prepise.
let projectsCorrupt = null;

// Besedilo v vrstici stanja, ki ga "Saved" ne sme izbrisati (flashSaved ga
// doda), dokler se stran ne nalozi znova.
let stickyProjectsWarning = '';

// Zeton zasilne seje (glej loadState), prazen v normalni seji.
let emergencyToken = '';

// Server je trajno zavrnil shranjevanje te zasilne seje (refused:
// "emergency"): datoteko je medtem spremenil nekdo drug. Ponovni poskusi
// (pollLiveMtime vsakih 5 s) bi bili samo se zavrnjeni, zato nehamo.
let emergencyRefused = false;

// Neprazen razlog, ko odjemalec sam ne sme shraniti nicesar: datoteka
// projektov je bila ob nalaganju neberljiva ali je ni bilo mogoce preimenovati.
// Ne zanasa se na server: ko datoteka spet postane berljiva, bi naslednje
// shranjevanje ali beacon ob zapiranju prepisal pravo datoteko z "Default".
// Nadaljuje se samo s ponovnim nalaganjem urejevalnika.
function savingBlockedReason()
{
	if( emergencyRefused )
		return 'saving is blocked: ChaserProjects.json was changed outside this emergency session (restored, repaired, or saved by another editor window) - reload the editor';
	if( !projectsCorrupt )
		return '';
	const kind = projectsProblemKind( projectsCorrupt );
	if( kind === 'unreadable' )
		return 'saving is blocked: ChaserProjects.json could not be read when the editor opened - reload the editor once the file is readable';
	if( kind === 'renameFailed' )
		return 'saving is blocked: ChaserProjects.json was corrupt and could not be kept as a copy - reload the editor once the file is fixed or moved';
	return '';
}

function projectsProblemKind( info )
{
	// Starejsi server ne poslje "kind".
	if( info.kind === 'unreadable' || info.kind === 'renameFailed' || info.kind === 'corrupt' )
		return info.kind;
	return info.backup ? 'corrupt' : 'renameFailed';
}

// Glasno opozorilo o datoteki projektov: dialog in trajna vrstica stanja.
// Besedilo mora povedati natanko, kaj se je zgodilo z datoteko.
function warnProjectsCorrupt( info, whenSaving )
{
	const kind = projectsProblemKind( info );
	const reason = info.reason || 'unknown';
	let what;
	let where;
	let then;
	if( kind === 'unreadable' )
	{
		what = 'ChaserProjects.json exists but could not be read.';
		where = 'The file was NOT renamed or changed.';
		then = 'The editor shows a single "Default" project rebuilt from ChaserSequences.json, but saving is BLOCKED until the file can be read again ' +
			'(check its permissions, or download it if it lives in iCloud). Close the editor before you fix the file, then reopen it.';
		stickyProjectsWarning = 'Projects file unreadable - saving blocked';
	}
	else if( kind === 'renameFailed' )
	{
		what = 'ChaserProjects.json is corrupt and could not be renamed to a backup copy.';
		where = `Rename error: ${ info.renameError || 'unknown' }\nThe file was NOT changed.`;
		then = 'Saving is BLOCKED so nothing can overwrite it. Close the editor, move or repair the file by hand, then reopen the editor.';
		stickyProjectsWarning = 'Projects file corrupt - saving blocked';
	}
	else
	{
		what = whenSaving
			? 'ChaserProjects.json on disk was corrupt when the editor saved.'
			: 'ChaserProjects.json was corrupt and could not be loaded.';
		where = `It was kept as:\n${ info.backup }`;
		then = ( whenSaving
			? 'Your current editor state was saved as a new file.'
			: 'The editor rebuilt a single "Default" project from ChaserSequences.json. It is NOT saved yet; your first edit will create a new ChaserProjects.json. Your other projects are only in the kept copy.' ) +
			'\n\nOld "ChaserSequences - <name>.json" files are not deleted while that copy sits next to ChaserProjects.json. Delete or move the copy once you have recovered what you need.\n\nClose the editor before you restore or merge projects from the copy into ChaserProjects.json; an open emergency editor refuses to save over a file changed behind its back.';
		stickyProjectsWarning = `Projects file was corrupt - kept as ${ String( info.backup ).split( /[\\/]/ ).pop() }`;
	}
	console.warn( `${ what } ${ reason } ${ info.backup || '' }` );
	const line = document.getElementById( 'saveState' );
	if( line )
	{
		line.textContent = stickyProjectsWarning;
		line.title = info.backup || reason;
		line.classList.add( 'error' );
	}
	return uiAlert( `${ what }\n\n${ where }\n\nReason: ${ reason }\n\n${ then }` );
}

// The one place the write guard lives, so the pagehide beacon below cannot
// grow a second, subtly different copy of it. See saveState() for why it
// exists at all.
function saveAllowed()
{
	return stateLoaded && state.projects.length > 0 && !savingBlockedReason();
}

// Set by Publish, cleared once a save that published has landed. A failed
// publish keeps it set, so the retry publishes too instead of silently
// degrading into a held save.
let publishRequested = false;
let holdUnsupported = false;

function publishing()
{
	return state.pluginMode === 'live' || publishRequested;
}

function statePayload()
{
	const p = project();
	return {
		activeProject: p ? p.name : '',
		projects: state.projects,
		plugin: pluginPayload(),
		// One file per project as well, so a plugin instance can be
		// pointed at a project other than the one open here.
		projectPlugins: allProjectPayloads(),
		// Samo v zasilni seji (glej loadState); prazen niz server ignorira.
		emergencyToken,
		// The curves, once: the editor's own form for ChaserProjects.json,
		// and the 256 samples server.py merges into every plugin file.
		envelopes: state.envelopes,
		pluginEnvelopes: pluginEnvelopesPayload(),
		// Hold: false = write ChaserProjects.json only. The derived plugin
		// payloads are still sent, so the server can say what is pending.
		publish: publishing(),
		pluginMode: state.pluginMode,
	};
}

// Only the newest save may speak for the indicator. Saves can overlap (a
// debounced one and an explicit one), and an older request that fails late
// must not paint "Not saved" over a newer one that already succeeded -- nor
// the other way round.
let saveGeneration = 0;
let saveFailed = false;

async function saveState()
{
	clearTimeout( saveTimer );

	// NEVER write a state that was never loaded. This destroyed the user's real
	// work once: a script failed to load, loadState() threw partway through and
	// left state.projects empty, and the "+ New" button -- which begins with
	// `await saveState()` -- then wrote {projects: []} straight over
	// ChaserProjects.json AND the derived ChaserSequences.json. Three projects
	// and every hand-built sequence, gone in one click, with the window looking
	// merely empty rather than broken.
	//
	// Same class of bug as "Hide all" silently wiping the sequences (see
	// Chaser/CLAUDE.md): a failure has to stay a failure and must not turn
	// itself into a destructive save. state.projects is never legitimately
	// empty -- loadState() always produces at least one, and deleting the last
	// project is refused -- so zero means "not loaded", every time.
	// Blokirano zaradi datoteke projektov: glasno, z lepljivim "Not saved".
	// unsavedChanges se tu ne spreminja: ce urejanja ni bilo, ga ni (sicer bi
	// preklop na Live spraseval o neobjavljenih spremembah, ki jih ni).
	if( savingBlockedReason() )
	{
		showSaveError( savingBlockedReason() );
		return false;
	}
	if( !saveAllowed() )
	{
		console.warn( 'saveState() refused: editor state was never loaded — not overwriting the files on disk.' );
		return false;
	}

	// Resolves true/false and never throws. Callers like "+ New" and the
	// project switch `await` this before doing anything else; an unhandled
	// rejection there used to abort the whole action, while a 409/400/500 was
	// silently reported as "Saved". Every edit here goes live in Resolume, so
	// a save that did not land has to say so where you can see it.
	// Every write path funnels through here, so this is where an edit becomes
	// an undo step (a no-op when nothing changed since the last one).
	noteUndoableChange();

	const generation = ++saveGeneration;
	// Cleared BEFORE the request, because the payload is built right now and
	// covers every edit made so far. An edit made while the request is in
	// flight sets it again; a failure below puts it back.
	unsavedChanges = false;
	let error = null;
	const payload = statePayload();
	try
	{
		const res = await fetch( '/api/state', {
			method: 'POST',
			headers: { 'Content-Type': 'application/json' },
			body: JSON.stringify( payload ),
		} );
		if( res.ok )
		{
			let data = null;
			try
			{
				data = await res.json();
			}
			catch ( e )
			{
				// An older server answers {ok: true} only, or nothing parseable.
			}
			if( payload.publish )
				publishRequested = false;
			// A server that predates Hold answers {ok: true} and publishes
			// regardless. The page is served per request, so new JS can easily
			// be talking to an old server process -- and a Hold that silently
			// does not hold is worse than no Hold at all. Say so.
			holdUnsupported = !payload.publish && !( data && data.published === false );
			// Same trap for envelopes: a server process older than this page
			// writes the projects file without them, and they are gone on the
			// next launch. That is a save that did not land.
			if( !( data && data.envelopes === true ) )
				error = 'the server is too old to keep envelopes — quit the app (⌘Q) and reopen it';
			if( data && Array.isArray( data.pending ) )
				state.pending = data.pending;
			if( data && typeof data.publishedProject === 'string' )
				state.publishedProject = data.publishedProject;
			renderPluginMode();
			// Datoteka na disku je bila pokvarjena in je server pred tem
			// zapisom naredil kopijo: to mora uporabnik videti.
			if( data && data.projectsCorrupt && typeof data.projectsCorrupt === 'object' )
				warnProjectsCorrupt( data.projectsCorrupt, true );
		}
		else
		{
			let detail = '';
			try
			{
				const data = await res.json();
				detail = data && data.error ? String( data.error ) : '';
				if( data && data.refused === 'emergency' )
					emergencyRefused = true;
			}
			catch ( e )
			{
				// Not JSON -- the status line is all there is.
			}
			error = `server said ${ res.status }${ detail ? ': ' + detail : '' }`;
		}
	}
	catch ( e )
	{
		error = 'server unreachable';
	}

	if( error )
		unsavedChanges = true;
	if( generation !== saveGeneration )
		return !error;// a newer save owns the indicator now

	if( error )
		showSaveError( error );
	else
		flashSaved();
	return !error;
}

let savedFlashTimer = null;
function flashSaved()
{
	const el = document.getElementById( 'savedIndicator' );
	saveFailed = false;
	el.classList.remove( 'error' );
	el.textContent = 'Saved';
	el.title = '';
	el.classList.add( 'show' );
	clearTimeout( savedFlashTimer );
	savedFlashTimer = setTimeout( () => el.classList.remove( 'show' ), 1200 );
	// The quiet record in the status line; the toolbar chip only speaks up
	// when a save fails.
	const line = document.getElementById( 'saveState' );
	const now = new Date();
	const pad = n => String( n ).padStart( 2, '0' );
	line.textContent = `Saved ${ pad( now.getHours() ) }:${ pad( now.getMinutes() ) }:${ pad( now.getSeconds() ) }`;
	line.title = '';
	line.classList.remove( 'error' );
	// Opozorilo o datoteki projektov ostane vidno tudi po uspesnem shranjevanju.
	if( stickyProjectsWarning )
	{
		line.textContent = `${ stickyProjectsWarning } (${ line.textContent })`;
		line.classList.add( 'error' );
	}
}

// Sticky, unlike "Saved": it stays until a save actually lands, because the
// one thing worse than a failed save is not noticing it before the show.
function showSaveError( reason )
{
	const el = document.getElementById( 'savedIndicator' );
	saveFailed = true;
	clearTimeout( savedFlashTimer );
	// Short, fixed words in the chip so they never truncate in a full
	// toolbar; the reason goes in the tooltip and, in full, in the status line.
	el.textContent = 'Not saved';
	el.title = `Not saved — ${ reason }. Your last change has NOT reached ChaserSequences.json, so Resolume is still playing the previous version. ` +
		'The editor retries on its own while the server is reachable, and on your next edit.';
	el.classList.add( 'show', 'error' );
	const line = document.getElementById( 'saveState' );
	line.textContent = `Not saved — ${ reason }`;
	line.title = el.title;
	line.classList.add( 'error' );
}

// ⌘R or closing the window inside the 300 ms debounce used to drop the last
// edit on the floor. sendBeacon is the one request a page is still allowed to
// start while it is going away (a plain fetch is cancelled with the page).
//
// Same guard as saveState(), via the same function -- this is a write path,
// and write paths are exactly where this editor has destroyed work before.
//
// Sent as text/plain on purpose: it is a CORS-safelisted type, so no browser
// refuses the beacon over its type, and server.py parses the body as JSON
// whatever the header says. Beacons are capped at 64 KB of payload; if the
// state ever outgrows that, sendBeacon returns false and we say so in the
// console -- the page is leaving, there is nowhere else left to say it.
function flushPendingSave()
{
	if( !unsavedChanges || !saveAllowed() )
		return;
	clearTimeout( saveTimer );
	const body = new Blob( [ JSON.stringify( statePayload() ) ], { type: 'text/plain;charset=UTF-8' } );
	if( navigator.sendBeacon && navigator.sendBeacon( '/api/state', body ) )
		unsavedChanges = false;
	else
		console.warn( `Could not flush the pending save on unload (${ body.size } bytes).` );
}

// Both, because neither alone covers every host: WKWebView's reload and
// Safari's back/forward cache are reliable about pagehide, some Chrome paths
// only about beforeunload. The second one finds nothing unsaved and returns.
window.addEventListener( 'pagehide', flushPendingSave );
window.addEventListener( 'beforeunload', flushPendingSave );

// ---------------------------------------------------------------------------
// Live / Hold
//
// LIVE is the editor as it always was: every edit lands in the files Resolume
// plays within ~300 ms, and switching project here repoints every plugin
// instance on "Active (editor)".
//
// HOLD is for editing during a show. Edits still autosave into
// ChaserProjects.json -- nothing typed is ever lost -- but ChaserSequences.json
// and the per-project "ChaserSequences - <name>.json" files are left exactly
// as they are, and switching project here repoints nothing. Publish writes
// them all at once. A half-built sequence never flashes onto the wall, and a
// glance at a different project's layout does not swap the wall's sequences.
//
// "Pending" is answered by the server comparing those files with what Publish
// would write, not by counting edits here: undoing back to the published state
// then reads as nothing pending, and it survives a relaunch.
// ---------------------------------------------------------------------------

function renderPluginMode()
{
	const hold = state.pluginMode === 'hold';
	document.body.classList.toggle( 'hold-mode', hold );
	// The setting itself (Settings > Plugins). Re-rendered after every
	// answer, so "Keep holding" puts the tick back.
	const toggle = document.getElementById( 'holdToggle' );
	toggle.checked = hold;

	const pending = state.pending.length;
	const publishBtn = document.getElementById( 'publishBtn' );
	// Only in Hold, and only lit (mint, "on") when something is held back:
	// a Publish that would write nothing is disabled rather than inviting.
	publishBtn.disabled = !hold || pending === 0;
	publishBtn.classList.toggle( 'has-pending', hold && pending > 0 );

	// The amber chip says THAT edits are held, never a file count -- one edit
	// touches two derived files, and "2 files" read as two edits. The files
	// are in the tooltip for whoever needs them.
	const chip = document.getElementById( 'holdChip' );
	chip.textContent = pending > 0 ? 'HOLD · edits held' : 'HOLD · nothing held';
	chip.title = pending > 0
		? 'Held back from Resolume until you Publish:\n' + state.pending.join( '\n' )
		: 'Hold is on, and Resolume is playing exactly what the editor shows.';

	// A Hold that does not hold is worse than none: red, in the toolbar.
	const info = document.getElementById( 'pendingInfo' );
	const broken = hold && holdUnsupported;
	info.classList.toggle( 'error', broken );
	info.textContent = broken ? 'Hold NOT working' : '';
	info.title = broken
		? 'Hold is NOT working: the server is too old and still writes every edit to the files Resolume plays. Quit the app (⌘Q) and reopen it.'
		: '';

	// The status line always names the wall Resolume plays, in the
	// operator's words.
	// The mode word is set apart (ink, bold) so it reads at arm's length
	// without spending a colour.
	const plays = document.getElementById( 'playsInfo' );
	const p = project();
	const openName = p ? p.name : '';
	const say = ( word, rest ) => { plays.innerHTML = `<b class="mode-word">${ word }</b> · ${ escapeHtml( rest ) }`; };
	if( !hold )
	{
		say( 'Live', openName ? `Resolume plays "${ openName }"` : 'every edit goes straight to Resolume' );
		plays.title = 'Every edit reaches Resolume within a moment. Settings > Hold edits until Publish holds them back.';
		return;
	}
	if( broken )
	{
		say( 'Hold is NOT working', 'every edit still reaches Resolume — quit the app (⌘Q) and reopen it' );
		plays.title = info.title;
		return;
	}
	const played = state.publishedProject || openName;
	say( 'Hold', pending > 0
		? `Resolume plays "${ played }" as last published · your edits are held until Publish`
		: `Resolume plays "${ played }" as you see it` );
	plays.title = chip.title;
}

async function publishNow()
{
	publishRequested = true;
	return saveState();
}

async function setPluginMode( mode )
{
	if( mode === state.pluginMode )
		return;
	if( mode === 'hold' )
	{
		// An edit still inside the debounce was made while Live, so it goes
		// out as Live before the hold starts.
		if( unsavedChanges )
			await saveState();
		state.pluginMode = 'hold';
		renderPluginMode();
		await saveState();
		return;
	}

	// Leaving Hold publishes by definition -- Live means the files follow the
	// editor -- so when anything is held back, ask first. An edit still in
	// the debounce is saved (held) first, so the count in the question is the
	// server's real answer rather than whatever the last save reported.
	if( unsavedChanges )
		await saveState();
	if( state.pending.length > 0 || unsavedChanges )
	{
		const n = state.pending.length;
		const ok = await uiConfirm(
			`${ n > 0 ? n + ' plugin file(s) have' : 'There are' } unpublished changes.\n\n` +
			'Going Live publishes them now, and from then on every edit goes straight to Resolume.',
			{ okLabel: 'Publish & go Live', cancelLabel: 'Keep holding' }
		);
		if( !ok )
			return;
	}
	state.pluginMode = 'live';
	renderPluginMode();
	await saveState();
}

// Settings > Plugins > "Hold edits until Publish". Turning it off runs the
// same "Publish & go Live / Keep holding" question as before; the render
// after it puts the tick back when the answer was Keep holding.
document.getElementById( 'holdToggle' ).addEventListener( 'change', async ( ev ) => {
	await setPluginMode( ev.target.checked ? 'hold' : 'live' );
	renderPluginMode();
} );
document.getElementById( 'publishBtn' ).addEventListener( 'click', () => publishNow() );

// ---------------------------------------------------------------------------
// Undo / redo
//
// Snapshot-based: the editor's whole document is plain JSON already (it is
// exactly what ChaserProjects.json holds), so an undo step is that JSON as it
// was before the edit. No per-operation inverse to get wrong, and every edit
// is covered without each call site having to opt in.
//
// Edits are noticed where they are SAVED: every mutation in this editor ends in
// scheduleSave() or saveState(), and both call noteUndoableChange(), which
// pushes the previous snapshot only if something actually changed. Selection,
// the current step, Play and Live/Hold are not part of the snapshot, so they
// are not undoable -- they are navigation, not edits.
//
// Grouping: a paint-drag opens a gesture, and everything until it closes is
// one step. Rapid edits of the same inspector field (a colour picker fires on
// every pixel of the drag) coalesce by key within kUndoCoalesceMs.
//
// Switching project in the dropdown CLEARS the history: the snapshot includes
// which project is open, so an undo reaching back past the switch would switch
// project too -- which in Live repoints every plugin. An undo must never do
// something that surprising to the wall.
// ---------------------------------------------------------------------------

const kUndoLimit = 100;
const kUndoCoalesceMs = 1500;
let undoStack = [];
let redoStack = [];
let undoBaseline = null;// JSON of the document as of the last noted change
let undoReady = false;
let undoGesture = null;// { pushed: bool } while a paint-drag is in progress
let undoNextKey = null;
let undoLastKey = null;
let undoLastTime = 0;

function undoSnapshot()
{
	return JSON.stringify( { a: state.activeIndex, p: state.projects, e: state.envelopes } );
}

function undoUiState()
{
	return { seq: state.currentSequenceIndex, step: state.currentStep, selection: state.selection.slice() };
}

// Marks the NEXT noted change as part of a run that may coalesce with the
// previous one carrying the same key.
function undoCoalesceKey( key )
{
	undoNextKey = key;
}

function beginUndoGesture()
{
	undoGesture = { pushed: false };
}

function endUndoGesture()
{
	undoGesture = null;
}

function noteUndoableChange()
{
	if( !undoReady )
		return;
	const json = undoSnapshot();
	const key = undoNextKey;
	undoNextKey = null;
	if( json === undoBaseline )
		return;

	const now = Date.now();
	let coalesce = false;
	if( undoGesture )
		coalesce = undoGesture.pushed;
	else if( key && key === undoLastKey && now - undoLastTime < kUndoCoalesceMs )
		coalesce = true;

	if( !coalesce )
	{
		// The UI stored is where the change HAPPENED, so undoing it brings
		// you back to the sequence and step it was made on.
		undoStack.push( { json: undoBaseline, ui: undoUiState() } );
		if( undoStack.length > kUndoLimit )
			undoStack.shift();
		redoStack = [];
		if( undoGesture )
			undoGesture.pushed = true;
	}
	undoLastKey = key;
	undoLastTime = now;
	undoBaseline = json;
	renderUndoButtons();
}

function resetUndoHistory()
{
	undoStack = [];
	redoStack = [];
	undoGesture = null;
	undoLastKey = null;
	undoBaseline = undoSnapshot();
	undoReady = true;
	renderUndoButtons();
}

// A restored snapshot carries its own anchors, so normally there is nothing
// to repair. But "captureAnchors after every mutation of seq.steps" is the
// rule that keeps sequences following the layout, and an undo IS a mutation
// of seq.steps -- so any sequence whose anchors no longer line up with its
// steps is re-anchored. Matching ones are left alone on purpose: anchors that
// deliberately still describe an older layout (a remap declined at Refresh)
// are what the ⟳ button resolves against later.
function repairAnchorsAfterRestore()
{
	const p = project();
	if( !p )
		return;
	for( const seq of p.sequences )
	{
		if( !Array.isArray( seq.anchors ) )
			continue;
		const consistent = seq.anchors.length === seq.steps.length &&
			seq.steps.every( ( step, i ) => Array.isArray( seq.anchors[ i ] ) && seq.anchors[ i ].length === step.length );
		if( !consistent )
			captureAnchors( seq );
	}
}

function restoreUndoEntry( entry )
{
	stopPlay();
	endPaint();
	const snap = JSON.parse( entry.json );
	state.projects = snap.p;
	state.envelopes = Array.isArray( snap.e ) ? snap.e : state.envelopes;
	state.activeIndex = Math.max( 0, Math.min( snap.a, state.projects.length - 1 ) );
	const seqs = projectSequences();
	state.currentSequenceIndex = Math.max( 0, Math.min( entry.ui.seq, seqs.length - 1 ) );
	const seq = currentSequence();
	state.currentStep = seq ? Math.max( 0, Math.min( entry.ui.step, seq.steps.length - 1 ) ) : 0;
	const names = new Set( projectSlices().map( s => s.sliceName ) );
	state.selection = entry.ui.selection.filter( n => names.has( n ) );
	// A view the restore took away (an undone "New view") falls back to All.
	applyViewForMode();
	repairAnchorsAfterRestore();
	envUi.selected = new Set();// anchor indices may name other anchors now
	undoBaseline = undoSnapshot();
	undoLastKey = null;
	renderAll();
	renderUndoButtons();
	// Through the normal debounce, guard and Live/Hold rules like any edit.
	scheduleSave();
}

function undo()
{
	if( !undoReady || undoStack.length === 0 )
		return false;
	const entry = undoStack.pop();
	redoStack.push( { json: undoSnapshot(), ui: undoUiState() } );
	restoreUndoEntry( entry );
	return true;
}

function redo()
{
	if( !undoReady || redoStack.length === 0 )
		return false;
	const entry = redoStack.pop();
	undoStack.push( { json: undoSnapshot(), ui: undoUiState() } );
	restoreUndoEntry( entry );
	return true;
}

function renderUndoButtons()
{
	const u = document.getElementById( 'undoBtn' );
	const r = document.getElementById( 'redoBtn' );
	u.disabled = undoStack.length === 0;
	r.disabled = redoStack.length === 0;
}

document.getElementById( 'undoBtn' ).addEventListener( 'click', () => undo() );
document.getElementById( 'redoBtn' ).addEventListener( 'click', () => redo() );

// Text fields keep their own native undo; everything else is the editor's.
// Narrower than isTypingTarget() on purpose: a checkbox or a dropdown that
// still has focus after a click must not swallow ⌘Z.
function isTextEntry( el )
{
	if( !el )
		return false;
	if( el.tagName === 'TEXTAREA' || el.isContentEditable )
		return true;
	if( el.tagName !== 'INPUT' )
		return false;
	return [ 'text', 'number', 'search', 'email', 'url', 'password', 'tel', '' ].indexOf( ( el.type || '' ).toLowerCase() ) >= 0;
}

// The app's native Edit > Undo / Redo menu items call this (ChaserEditorApp.m,
// editorUndo:/editorRedo:). The KEY presses never need it -- WKWebView hands
// ⌘Z to the page first and the keydown handler below prevents the menu from
// firing -- but a CLICK on the menu item has no keydown at all, and used to do
// nothing. Answers 'native' when a text field has focus, so the app sends the
// ordinary undo: down the responder chain and text editing keeps working.
window.chaserEditor = {
	undo,
	redo,
	menuCommand( command )
	{
		if( isTextEntry( document.activeElement ) )
			return 'native';
		if( isDialogOpen() )
			return 'busy';
		if( command === 'undo' )
			undo();
		else if( command === 'redo' )
			redo();
		return 'done';
	},
};

// One pictogram from the sprite in index.html, as markup. Markup rather than
// createElementNS so it can go straight into innerHTML next to a label.
function iconHtml( name, extraClass )
{
	return `<svg class="icon${ extraClass ? ' ' + extraClass : '' }" aria-hidden="true" focusable="false"><use href="#i-${ name }"/></svg>`;
}

// A <select> with a few short options, drawn as Resolume draws an option
// parameter while its segments fit: equal-width segments, the current one
// mint. The select itself stays in the DOM (hidden) with its ID, its
// listeners and its value, so nothing that reads or sets it changes; the
// segments only set it and fire 'change', and a value set from code repaints
// them because this one element's `value` setter is wrapped. Without a real
// DOM (the regress stub) it does nothing and the select is all there is.
function segmentSelect( id )
{
	const select = document.getElementById( id );
	const proto = typeof HTMLSelectElement !== 'undefined' &&
		Object.getOwnPropertyDescriptor( HTMLSelectElement.prototype, 'value' );
	if( !select || !proto || !select.options || !select.parentNode || typeof select.after !== 'function' )
		return;
	const group = document.createElement( 'span' );
	group.className = 'segmented';
	group.setAttribute( 'role', 'group' );
	const label = select.labels && select.labels[ 0 ];
	const word = label && label.querySelector( '.field-label' );
	group.setAttribute( 'aria-label', ( word || label || {} ).textContent ? ( word || label ).textContent.trim() : id );
	const buttons = [ ...select.options ].map( opt => {
		const b = document.createElement( 'button' );
		b.type = 'button';
		b.className = 'seg';
		b.textContent = opt.dataset.short || opt.textContent;
		b.title = select.title ? `${ opt.textContent } — ${ select.title }` : opt.textContent;
		b.addEventListener( 'click', () => {
			if( proto.get.call( select ) === opt.value )
				return;
			select.value = opt.value;
			select.dispatchEvent( new Event( 'change', { bubbles: true } ) );
		} );
		group.appendChild( b );
		return b;
	} );
	const paint = () => buttons.forEach( ( b, i ) => {
		const on = select.options[ i ].value === proto.get.call( select );
		b.classList.toggle( 'current', on );
		b.setAttribute( 'aria-pressed', on ? 'true' : 'false' );
	} );
	Object.defineProperty( select, 'value', {
		configurable: true,
		get() { return proto.get.call( this ); },
		set( v ) { proto.set.call( this, v ); paint(); },
	} );
	select.addEventListener( 'change', paint );
	select.classList.add( 'segmented-source' );
	select.after( group );
	paint();
}

// <details> menus (project actions, keys): a click on an action inside, a
// click anywhere outside, or Esc closes them -- <details> alone only closes
// on its own summary.
function closeMenus( except )
{
	for( const menu of document.querySelectorAll( 'details.menu[open]' ) )
		if( menu !== except )
			menu.open = false;
}

window.addEventListener( 'mousedown', ( ev ) => {
	const inMenu = ev.target && ev.target.closest && ev.target.closest( 'details.menu' );
	closeMenus( inMenu );
} );

window.addEventListener( 'keydown', ( ev ) => {
	if( ev.key !== 'Escape' || isDialogOpen() )
		return;
	const open = document.querySelectorAll( 'details.menu[open]' );
	if( open.length === 0 )
		return;
	ev.preventDefault();
	ev.stopImmediatePropagation();// an Esc that closes a menu stops nothing else
	const summary = open[ 0 ].querySelector( 'summary' );
	closeMenus();
	if( summary )
		summary.focus();
}, true );

for( const btn of document.querySelectorAll( '.menu-panel button' ) )
	btn.addEventListener( 'click', () => closeMenus() );

// After the loop above on purpose: a segment inside the preview popover sets
// a value, it is not a menu action, so it must not close the popover.
segmentSelect( 'stepsPerBeatSelect' );
segmentSelect( 'viewSelect' );

function renderAll()
{
	renderProjectSelect();
	renderSourceSelect();
	renderViewControls();
	renderEnvelopeList();
	renderAnchorFields();
	renderSequenceList();
	renderSliceList();
	renderStepBar();
	renderPixelmapToolbar();
	renderExportInfo();
	renderInspector();
	renderDirectionsPanel();
	renderPluginMode();
	computeTransform();
	render();
}

// ---------------------------------------------------------------------------
// Canvas
// ---------------------------------------------------------------------------

function computeTransform()
{
	// Pixelmap mode fits the whole composition/screen rect, not the slice
	// bounding box -- cropping to the slices would hide the very margins a
	// test card is there to check.
	if( state.mode === 'pixelmap' )
	{
		transform = viewTransform( computePixelmapTransform() );
		return;
	}

	const slices = projectSlices();
	if( slices.length === 0 )
	{
		transform = { scale: 1, offsetX: 0, offsetY: 0 };
		return;
	}
	// Fit to every slice, hidden ones included, so toggling visibility
	// never makes the whole stage jump around under the cursor. Izjema je
	// delovni pogled po meri zunaj strani Views: tam se vidnost ne spreminja,
	// zato platno zapolnijo samo slici pogleda (npr. brez zaslonov za live
	// feed).
	let fitSlices = slices;
	if( state.mode !== 'views' && activeViewObject() )
	{
		const inView = slices.filter( s => !isHidden( s ) );
		if( inView.length > 0 )
			fitSlices = inView;
	}
	const minX = Math.min( ...fitSlices.map( s => s.minX ) );
	const minY = Math.min( ...fitSlices.map( s => s.minY ) );
	const maxX = Math.max( ...fitSlices.map( s => s.maxX ) );
	const maxY = Math.max( ...fitSlices.map( s => s.maxY ) );
	const w = Math.max( 1, maxX - minX );
	const h = Math.max( 1, maxY - minY );
	transform = viewTransform( fitRect( minX, minY, w, h ) );
}

// Fits a map-space rect into the canvas with the usual 24 px margin -- and,
// at fit, clear of the view controls in the corner (#canvasTools). It tries
// keeping a strip free along the bottom and one along the right, and takes
// whichever leaves the wall bigger: a wall that is height-bound gives up a
// little width it was not using anyway, and vice versa. Without this a
// height-bound wall ran under the controls and its corner slice was covered.
// Also used by the Pixelmap PREVIEW (computePixelmapTransform); the export
// never fits anything.
function fitRect( minX, minY, w, h )
{
	const pad = 24 * devicePixelRatio;
	const tools = document.getElementById( 'canvasTools' );
	const k = canvasScale();
	const gap = 6;// CSS px between the controls and the wall
	const toolsW = tools && tools.offsetWidth > 0 ? ( tools.offsetWidth + 10 + gap ) * k : 0;
	const toolsH = tools && tools.offsetHeight > 0 ? ( tools.offsetHeight + 10 + gap ) * k : 0;
	const reserves = toolsW > 0
		? [ { right: 0, bottom: Math.max( 0, toolsH - pad ) }, { right: Math.max( 0, toolsW - pad ), bottom: 0 } ]
		: [ { right: 0, bottom: 0 } ];
	let best = null;
	for( const r of reserves )
	{
		const availW = Math.max( 1, canvas.width - pad * 2 - r.right );
		const availH = Math.max( 1, canvas.height - pad * 2 - r.bottom );
		const scale = Math.max( 0.001, Math.min( availW / w, availH / h ) );
		if( !best || scale > best.scale )
			best = {
				scale,
				offsetX: pad - minX * scale + ( availW - w * scale ) / 2,
				offsetY: pad - minY * scale + ( availH - h * scale ) / 2,
			};
	}
	return best;
}

// ---------------------------------------------------------------------------
// Zoom & pan
//
// A view is a zoom and a pan applied ON TOP of the fit transform above:
// canvas = fit( map ) * zoom + pan, with pan in canvas (backing-store) pixels.
// `transform` is the result, and everything that turns the mouse into a slice
// -- hitTestSlice, the box, the paint stroke, the Pixelmap lasso, the labels --
// already goes through `transform`, so they all keep working at any zoom with
// no code of their own.
//
// The Pixelmap EXPORT never sees any of this. exportPixelmap() hands
// drawPixelmap() an identity transform of its own and never reads `transform`;
// that is what keeps the exported PNG byte-identical whatever the preview is
// zoomed to (see "One renderer, two transforms" in Chaser/CLAUDE.md).
//
// One view per mode, because the two modes fit different rects (slices vs the
// whole composition). Neither is stored: zoom is how you are looking right
// now, not part of the wall. Switching project or map resets to fit.
// ---------------------------------------------------------------------------

const kZoomMin = 0.5;
const kZoomMax = 40;
const views = {
	sequences: { zoom: 1, panX: 0, panY: 0 },
	factory: { zoom: 1, panX: 0, panY: 0 },
	directions: { zoom: 1, panX: 0, panY: 0 },
	pixelmap: { zoom: 1, panX: 0, panY: 0 },
};

function currentView()
{
	return views[ state.mode ] || views.sequences;
}

function viewTransform( fit )
{
	const v = currentView();
	return {
		scale: fit.scale * v.zoom,
		offsetX: fit.offsetX * v.zoom + v.panX,
		offsetY: fit.offsetY * v.zoom + v.panY,
	};
}

function isFitView( v )
{
	return v.zoom === 1 && v.panX === 0 && v.panY === 0;
}

// Keeps the map point under (cx, cy) where it is -- zooming "at the cursor".
// canvas = A * z + pan for that point's fitted position A, so holding it fixed
// across z -> z' gives pan' = c - ( c - pan ) * z' / z.
function zoomAt( cx, cy, factor )
{
	const v = currentView();
	const zoom = Math.min( kZoomMax, Math.max( kZoomMin, v.zoom * factor ) );
	const f = zoom / v.zoom;
	if( !isFinite( f ) || f === 1 )
		return;
	v.panX = cx - ( cx - v.panX ) * f;
	v.panY = cy - ( cy - v.panY ) * f;
	v.zoom = zoom;
	afterViewChange();
}

function zoomCentre( factor )
{
	zoomAt( canvas.width / 2, canvas.height / 2, factor );
}

function panBy( dx, dy )
{
	if( !dx && !dy )
		return;
	const v = currentView();
	v.panX += dx;
	v.panY += dy;
	afterViewChange();
}

function resetView( mode )
{
	const v = views[ mode || state.mode ];
	v.zoom = 1;
	v.panX = 0;
	v.panY = 0;
	if( !mode || mode === state.mode )
		afterViewChange();
}

// A different wall (project switch, Refresh, another map) must not open at
// whatever zoom the previous one was left at -- it could be an empty corner.
function resetAllViews()
{
	resetView( 'sequences' );
	resetView( 'factory' );
	resetView( 'directions' );
	resetView( 'pixelmap' );
}

function afterViewChange()
{
	computeTransform();
	scheduleRender();
	renderZoomControls();
}

// Wheel and pinch fire far faster than a frame; draw once per frame.
let renderQueued = false;
function scheduleRender()
{
	if( renderQueued )
		return;
	renderQueued = true;
	const next = typeof requestAnimationFrame === 'function' ? requestAnimationFrame : ( fn ) => setTimeout( fn, 16 );
	next( () => {
		renderQueued = false;
		render();
	} );
}

function renderZoomControls()
{
	const v = currentView();
	document.getElementById( 'zoomReadout' ).textContent = `${ Math.round( v.zoom * 100 ) }%`;
	document.getElementById( 'zoomFitBtn' ).disabled = isFitView( v );
	document.getElementById( 'zoomInBtn' ).disabled = v.zoom >= kZoomMax;
	document.getElementById( 'zoomOutBtn' ).disabled = v.zoom <= kZoomMin;
}

// Backing-store pixels per CSS pixel, measured (see canvasPoint()).
function canvasScale()
{
	const rect = canvas.getBoundingClientRect();
	return rect.width > 0 ? canvas.width / rect.width : devicePixelRatio;
}

// ⌘/Ctrl + wheel zooms at the cursor -- and that is also what a trackpad pinch
// is in Chrome (a wheel event with ctrlKey set). A plain wheel or two-finger
// scroll pans. A mouse-wheel notch (a delta of ~100) is one fixed 1.25x step,
// the same as ⌘+; a pinch arrives as many small deltas and zooms smoothly.
// Scaling the notch by its delta instead made six notches 1800%.
canvas.addEventListener( 'wheel', ( ev ) => {
	ev.preventDefault();
	const unit = ev.deltaMode === 1 ? 16 : ev.deltaMode === 2 ? canvas.clientHeight : 1;
	if( ev.ctrlKey || ev.metaKey )
	{
		if( pinch )
			return;// WebKit already zooms this pinch through the gesture events
		const [ x, y ] = canvasPoint( ev );
		const d = ev.deltaY * unit;
		if( Math.abs( d ) >= 50 )
			zoomAt( x, y, d < 0 ? 1.25 : 1 / 1.25 );
		else
			zoomAt( x, y, Math.exp( -d * 0.01 ) );
		return;
	}
	const k = canvasScale();
	panBy( -ev.deltaX * unit * k, -ev.deltaY * unit * k );
	// The wall moved under a still pointer: what it points at changed.
	if( ( state.mode === 'sequences' || state.mode === 'views' ) && !paint && !box )
	{
		const [ x, y ] = canvasPoint( ev );
		const hit = hitTestSlice( x, y );
		hoverSliceName = hit ? hit.sliceName : null;
		updateCanvasCursor();
	}
}, { passive: false } );

// Safari and the WKWebView app report a pinch as WebKit gesture events instead
// of ctrl+wheel. `scale` is relative to the gesture's start, so it is applied
// to the zoom the gesture began at.
let pinch = null;
canvas.addEventListener( 'gesturestart', ( ev ) => {
	ev.preventDefault();
	const [ x, y ] = canvasPoint( ev );
	pinch = { zoom: currentView().zoom, x, y };
} );
canvas.addEventListener( 'gesturechange', ( ev ) => {
	if( !pinch )
		return;
	ev.preventDefault();
	zoomAt( pinch.x, pinch.y, pinch.zoom * ev.scale / currentView().zoom );
} );
canvas.addEventListener( 'gestureend', ( ev ) => {
	ev.preventDefault();
	pinch = null;
} );

// Space + drag (or the middle button) pans. Space is also Play, so Play moved
// from keydown to keyup: a tap plays, a hold that dragged only panned.
let panDrag = null;// { x, y } in client pixels, while a pan drag is held
let spaceHeld = false;
let spacePanned = false;

function updateCanvasCursor()
{
	let cursor = '';
	if( panDrag )
		cursor = 'grabbing';
	else if( spaceHeld )
		cursor = 'grab';
	else if( ( state.mode === 'sequences' || state.mode === 'views' || state.mode === 'directions' ) && projectSlices().length > 0 )
		cursor = hoverSliceName ? 'pointer' : 'crosshair';// crosshair = a box starts here
	if( canvas.style.cursor !== cursor )
		canvas.style.cursor = cursor;
}

// A click on the canvas leaves any field it came from. The paint and box
// handlers preventDefault their mousedown (no text selection mid-drag), and
// that also keeps the focus where it was -- so after typing in Steps or BPM,
// clicking the wall left the field focused and every shortcut after it
// (arrows, ⌥→, ⌘Z, ⌘V, Space) went into the field instead of the editor.
// Leaving the field commits it (`change`); if that opens a question (shorten
// the sequence?), this press must not also paint behind the dialog.
canvas.addEventListener( 'mousedown', ( ev ) => {
	const el = document.activeElement;
	if( !el || el === document.body || !isTypingTarget( el ) )
		return;
	el.blur();
	if( isDialogOpen() || isDialogRequested() )
	{
		ev.preventDefault();
		ev.stopImmediatePropagation();
	}
}, true );

// Capture phase, so it runs before the paint, box and lasso handlers on the
// same element and can keep them from also starting.
canvas.addEventListener( 'mousedown', ( ev ) => {
	if( !( ev.button === 1 || ( ev.button === 0 && spaceHeld ) ) )
		return;
	ev.preventDefault();
	ev.stopImmediatePropagation();
	panDrag = { x: ev.clientX, y: ev.clientY };
	if( spaceHeld )
		spacePanned = true;
	updateCanvasCursor();
}, true );

window.addEventListener( 'mousemove', ( ev ) => {
	if( !panDrag )
		return;
	const k = canvasScale();
	const dx = ( ev.clientX - panDrag.x ) * k;
	const dy = ( ev.clientY - panDrag.y ) * k;
	panDrag = { x: ev.clientX, y: ev.clientY };
	panBy( dx, dy );
} );

window.addEventListener( 'mouseup', () => {
	if( !panDrag )
		return;
	panDrag = null;
	updateCanvasCursor();
} );

// A Space released in another window never arrives here; don't stay in grab.
window.addEventListener( 'blur', () => {
	spaceHeld = false;
	spacePanned = false;
	panDrag = null;
	updateCanvasCursor();
} );

document.getElementById( 'zoomInBtn' ).addEventListener( 'click', () => zoomCentre( 1.25 ) );
document.getElementById( 'zoomOutBtn' ).addEventListener( 'click', () => zoomCentre( 1 / 1.25 ) );
document.getElementById( 'zoomFitBtn' ).addEventListener( 'click', () => resetView() );

function resizeCanvas()
{
	canvas.width = canvas.clientWidth * devicePixelRatio;
	canvas.height = canvas.clientHeight * devicePixelRatio;
	computeTransform();
	render();
}

// InputRect can be genuinely rotated on a real rig (confirmed on an actual
// Advanced Output setup: non-zero `orientation`, non-axis-aligned
// vertices), so slices are drawn and hit-tested as their real quad, not an
// axis-aligned box -- otherwise neighboring rotated slices visibly overlap
// on screen even though their real shapes don't.
// The quad to draw and hit-test against. Sequence mode is always InputRect;
// pixelmap mode follows the Input/Output switch, so clicking a slice in the
// Output view hits it where it actually is on the physical screen.
function sliceQuad( s )
{
	if( state.mode === 'pixelmap' )
		return pixelmapQuad( s );
	return Array.isArray( s.vertices ) && s.vertices.length >= 3 ? s.vertices : null;
}

function transformedVertices( s )
{
	const q = sliceQuad( s );
	if( !q )
		return null;
	return q.map( ( [ x, y ] ) => [
		x * transform.scale + transform.offsetX,
		y * transform.scale + transform.offsetY,
	] );
}

function polygonCentroid( pts )
{
	let cx = 0, cy = 0;
	for( const [ x, y ] of pts )
	{
		cx += x;
		cy += y;
	}
	return [ cx / pts.length, cy / pts.length ];
}

// Shoelace formula. Used to order nested/overlapping slices (e.g. three
// concentric squares) so the smallest always draws last -- on top of, and
// hit-testable ahead of, whatever bigger slice it sits inside.
function polygonArea( pts )
{
	let sum = 0;
	for( let i = 0; i < pts.length; ++i )
	{
		const [ x0, y0 ] = pts[ i ];
		const [ x1, y1 ] = pts[ ( i + 1 ) % pts.length ];
		sum += x0 * y1 - x1 * y0;
	}
	return Math.abs( sum ) / 2;
}

// Non-hidden slices with their canvas-space vertices precomputed, ordered
// biggest-first so a smaller slice nested inside a bigger one always draws
// on top of it. Draw the array as given; hit-test it in reverse, matching
// the existing "last drawn = on top = clicked first" rule.
function visibleSlicesBigToSmall( slices, includeHidden )
{
	const withPts = [];
	for( const s of slices )
	{
		if( !includeHidden && isHidden( s ) )
			continue;
		const pts = transformedVertices( s );
		if( !pts )
			continue;
		withPts.push( { s, pts, area: polygonArea( pts ) } );
	}
	withPts.sort( ( a, b ) => b.area - a.area );
	return withPts;
}

// True for a convex polygon regardless of vertex winding (CW or CCW) --
// mirrors chaser.frag's PointInQuad GLSL test, kept in sync deliberately
// so the preview and the real-time plugin agree on slice boundaries.
function pointInPolygon( px, py, pts )
{
	let hasPos = false, hasNeg = false;
	for( let i = 0; i < pts.length; ++i )
	{
		const [ x0, y0 ] = pts[ i ];
		const [ x1, y1 ] = pts[ ( i + 1 ) % pts.length ];
		const cross = ( x1 - x0 ) * ( py - y0 ) - ( y1 - y0 ) * ( px - x0 );
		if( cross > 0 ) hasPos = true;
		if( cross < 0 ) hasNeg = true;
	}
	return !( hasPos && hasNeg );
}

// The canvas palette. It mirrors the tokens in style.css (the canvas can't
// read CSS custom properties cheaply on every frame, so the values are
// repeated here -- change them together). The language is Resolume's: a lit
// slice is "on", Arena's mint (#80ffd2) with a dark label, exactly the way a
// connected clip or a selected column is drawn there; an unlit slice is a dark
// panel. The two differ hugely in lightness and the label flips weight as
// well as colour, so "is it on?" never rests on hue.
//
// An unlit slice is drawn as a dark LED panel: a fill a step above the black
// ground, a faint dot matrix a step lighter again, and an edge at 3.7:1
// against the ground (`gap`, the canvas's own colour) -- so the wall's SHAPE
// reads in the dark even when the step lights nothing.
//
// Selection (Pixelmap lasso, boxes, Directions, Factory borders, envelope
// anchors) is WHITE: mint already means lit, so selecting must not look like
// lighting.
const STAGE = {
	off: '#1d1d1d',
	offDot: '#2c2c2c',
	offEdge: '#666666',
	on: '#80ffd2',
	onEdge: '#a1fcd5',
	gap: '#000000',
	labelOff: '#e0e0e0',
	labelOn: '#1b1b1b',
	hiddenEdge: '#4f4f4f',
	hiddenLabel: '#7d7d7d',
	message: '#b3b3b3',
	select: '#ffffff',
	selectFill: 'rgba(255, 255, 255, 0.10)',
	// Factory grid borders that are not selected: secondary ink, dashed.
	border: '#b3b3b3',
	// Envelope graph: grid lines a step above the ground, handles in the
	// secondary ink, and the area under the curve a mint wash (it is how
	// lit the slice is).
	grid: '#262626',
	gridHalf: '#2f2f2f',
	handle: '#b3b3b3',
	handleLine: '#5f5f5f',
	litWash: 'rgba(128, 255, 210, 0.14)',
	// The Monitor's playhead: the step an instance in Resolume is playing,
	// as an inner ring in plain light ink with a dark gap. No hue on purpose
	// -- it is a position, not a state; and it is an inset ring, where a
	// selection is an outline with a wash. See drawMonitorPlayhead().
	playhead: '#f0f0f0',
	font: '"Noto Sans", system-ui, sans-serif',
};

// The dot matrix of an unlit panel. Built once per device pixel ratio, in
// SCREEN space on purpose: it is texture that says "LED panel", not the real
// pixel pitch (Pixelmap is where pitch means something), so it stays the same
// size at any zoom.
let ledPattern = null;
let ledPatternRatio = 0;
function unlitPanelFill()
{
	if( ledPattern && ledPatternRatio === devicePixelRatio )
		return ledPattern;
	const cell = Math.max( 4, Math.round( 6 * devicePixelRatio ) );
	const dot = Math.max( 1, Math.round( 1.5 * devicePixelRatio ) );
	const tile = document.createElement( 'canvas' );
	tile.width = cell;
	tile.height = cell;
	const t = tile.getContext && tile.getContext( '2d' );
	if( !t )
		return STAGE.off;
	t.fillStyle = STAGE.off;
	t.fillRect( 0, 0, cell, cell );
	t.fillStyle = STAGE.offDot;
	t.fillRect( ( cell - dot ) / 2, ( cell - dot ) / 2, dot, dot );
	ledPattern = ctx.createPattern( tile, 'repeat' ) || STAGE.off;
	ledPatternRatio = devicePixelRatio;
	return ledPattern;
}

// Canvas slice names: 'always' | 'hover' | 'off'. A per-viewer convenience
// (localStorage, try/catch): on a dense 80-slice wall the names are noise
// while painting, and the readout under the step bar still says them.
const kLabelModeKey = 'chaserEditor.labels';
let labelMode = 'always';

function restoreLabelMode()
{
	try
	{
		const saved = localStorage.getItem( kLabelModeKey );
		if( saved === 'always' || saved === 'hover' || saved === 'off' )
			labelMode = saved;
	}
	catch ( e )
	{
		// Storage unavailable: names stay on.
	}
	document.getElementById( 'labelModeSelect' ).value = labelMode;
}

document.getElementById( 'labelModeSelect' ).addEventListener( 'change', ( ev ) => {
	const v = ev.target.value;
	labelMode = v === 'hover' || v === 'off' ? v : 'always';
	try
	{
		localStorage.setItem( kLabelModeKey, labelMode );
	}
	catch ( e )
	{
		// Works for this session regardless.
	}
	render();
} );

// Only "always" labels slices in place. "On hover" names the slice under the
// pointer in a tag beside the pointer instead (drawHoverTag): drawn on the
// slice's centre, the name sat right under the cursor that was pointing at it.
function showsLabel( s )
{
	return labelMode === 'always';
}

// Canvas position of the pointer, for the hover tag. Null off the canvas.
let hoverPoint = null;

// What a slice's label says. In the Factory a slice is labelled with the
// step(s) that light it -- the order is what is being designed there, and
// the readout still names the slices.
function sliceLabelText( s, stepsByName )
{
	if( !stepsByName )
		return s.sliceName;
	const steps = stepsByName.get( s.sliceName );
	if( !steps || steps.length === 0 )
		return '–';
	return steps.length <= 2 ? steps.join( ' · ' ) : `${ steps[ 0 ] } · ${ steps[ 1 ] } …`;
}

function factoryStepsByName( seq )
{
	const map = new Map();
	if( !seq )
		return map;
	seq.steps.forEach( ( step, i ) => {
		for( const name of step )
		{
			if( !map.has( name ) )
				map.set( name, [] );
			const list = map.get( name );
			if( list[ list.length - 1 ] !== i + 1 )
				list.push( i + 1 );
		}
	} );
	return map;
}

// The "On hover" tag: the hovered slice's name on a dark plate, up and to the
// right of the pointer (flipped when that would leave the canvas), so the
// cursor never sits on the text it is asking about.
function drawHoverTag( name )
{
	if( !hoverPoint || !name )
		return;
	const k = devicePixelRatio;
	const fontPx = 14 * k;
	ctx.save();
	ctx.font = `600 ${ fontPx }px ${ STAGE.font }`;
	const tw = ctx.measureText( name ).width;
	const padX = 7 * k, h = fontPx + 9 * k;
	const w = tw + padX * 2;
	let x = hoverPoint[ 0 ] + 16 * k;
	let y = hoverPoint[ 1 ] - 16 * k - h;
	if( x + w > canvas.width - 4 * k )
		x = hoverPoint[ 0 ] - 16 * k - w;
	if( y < 4 * k )
		y = hoverPoint[ 1 ] + 20 * k;
	ctx.fillStyle = STAGE.gap;
	ctx.strokeStyle = STAGE.offEdge;
	ctx.lineWidth = 1 * k;
	ctx.fillRect( x, y, w, h );
	ctx.strokeRect( x + 0.5 * k, y + 0.5 * k, w - k, h - k );
	ctx.fillStyle = STAGE.labelOff;
	ctx.textAlign = 'left';
	ctx.textBaseline = 'middle';
	ctx.fillText( name, x + padX, y + h / 2 );
	ctx.restore();
}

function render()
{
	renderStageHint();
	if( state.mode === 'pixelmap' )
	{
		renderPixelmapPreview();
		return;
	}
	if( state.mode === 'envelopes' )
	{
		renderEnvelopeCanvas();
		return;
	}

	ctx.clearRect( 0, 0, canvas.width, canvas.height );

	const slices = projectSlices();
	if( slices.length === 0 )
	{
		ctx.fillStyle = STAGE.message;
		ctx.font = `500 ${ 17 * devicePixelRatio }px ${ STAGE.font }`;
		ctx.textAlign = 'center';
		ctx.textBaseline = 'middle';
		ctx.fillText( 'No slices in this project yet. Refresh pulls them in from Resolume.', canvas.width / 2, canvas.height / 2 );
		renderStageReadout( null, [] );
		return;
	}

	const seq = currentSequence();
	// Directions draws the wall unlit: nothing there is about a step, and
	// mint means lit there.
	const dirMode = state.mode === 'directions';
	// Views: prizgan = v izbranem pogledu (v All: viden pluginom); korak tu
	// ni pomemben.
	const activeNames = state.mode === 'views'
		? new Set( visibleSlices().map( s => s.sliceName ) )
		: new Set( seq && !dirMode ? ( seq.steps[ state.currentStep ] || [] ) : [] );
	const litNames = [];
	const stepsByName = state.mode === 'factory' ? factoryStepsByName( seq ) : null;

	function tracePath( pts )
	{
		ctx.beginPath();
		ctx.moveTo( pts[ 0 ][ 0 ], pts[ 0 ][ 1 ] );
		for( let i = 1; i < pts.length; ++i )
			ctx.lineTo( pts[ i ][ 0 ], pts[ i ][ 1 ] );
		ctx.closePath();
	}

	// `coveredBy` is every visible slice drawn AFTER this one, i.e. painted on
	// top of it. Empty for the hidden pass and for any slice nothing overlaps,
	// which is the normal wall -- those keep their label on the centroid
	// exactly as before.
	//
	// `avoid` is the list of label boxes already drawn in this pass. Hidden
	// slices often share a centre (a full-stage slice and the stack of
	// alternates hidden under it), and their names used to print on top of
	// each other ("SlSlice1"). A label that would land on an earlier one
	// tries the spots just inside its own edge instead, and is left out when
	// none is clear -- the readout and the list still name it.
	function labelSlice( s, pts, color, coveredBy, weight = 500, avoid = null )
	{
		const text = sliceLabelText( s, stepsByName );
		let [ cx, cy ] = polygonCentroid( pts );
		// Rough on-screen size estimate (bounding box of the transformed
		// points) just to decide whether the shape is too small to label.
		const xs = pts.map( p => p[ 0 ] );
		const ys = pts.map( p => p[ 1 ] );
		const w = Math.max( ...xs ) - Math.min( ...xs );
		const h = Math.max( ...ys ) - Math.min( ...ys );
		// Too small to label at all (in CSS pixels, so it means the same on a
		// retina screen and off one). A thin pillar still qualifies: its name
		// is turned to run along it below.
		if( Math.min( w, h ) <= 12 * devicePixelRatio || Math.max( w, h ) <= 24 * devicePixelRatio )
			return;
		const minPx = 10 * devicePixelRatio;
		let fontPx = Math.max( 11 * devicePixelRatio, Math.min( 17 * devicePixelRatio, Math.min( w, h ) / 6 ) );
		ctx.font = `${ weight } ${ fontPx }px ${ STAGE.font }`;
		// A tall thin slice (a pillar, a side strip) can't hold its name
		// across, and the name used to run into its neighbour's. Turn it to
		// read upwards instead -- only where nothing is drawn over it, so the
		// nested-slice placement below keeps working exactly as before.
		let tw = ctx.measureText( text ).width;
		const covered0 = coveredBy && coveredBy.some( o => pointInPolygon( cx, cy, o ) );
		if( !covered0 && tw > w * 0.9 && h > w * 1.5 )
		{
			fontPx = Math.max( minPx, Math.min( fontPx, w * 0.7 ) );
			ctx.font = `${ weight } ${ fontPx }px ${ STAGE.font }`;
			tw = ctx.measureText( text ).width;
			if( tw > h * 0.9 )
				return;
			const rect = [ cx - fontPx * 0.6, cy - tw / 2, cx + fontPx * 0.6, cy + tw / 2 ];
			if( avoid && avoid.some( r => rectsOverlap( r, rect ) ) )
				return;
			if( avoid )
				avoid.push( rect );
			ctx.save();
			ctx.translate( cx, cy );
			ctx.rotate( -Math.PI / 2 );
			ctx.fillStyle = color;
			ctx.textAlign = 'center';
			ctx.textBaseline = 'middle';
			ctx.fillText( text, 0, 0 );
			ctx.restore();
			return;
		}
		// Too wide across: shrink to fit rather than spill onto a neighbour.
		if( tw > w * 0.9 )
		{
			fontPx = Math.max( minPx, fontPx * ( w * 0.9 ) / tw );
			ctx.font = `${ weight } ${ fontPx }px ${ STAGE.font }`;
			tw = ctx.measureText( text ).width;
		}

		// Concentric slices share a centre, so the centroid of every one but
		// the smallest is buried under the next one in -- only the innermost
		// label survived. When that happens, look for a spot inside this
		// slice's own visible band instead.
		const bbox = [ Math.min( ...xs ), Math.min( ...ys ), Math.max( ...xs ), Math.max( ...ys ) ];
		const covered = coveredBy && coveredBy.some( o => pointInPolygon( cx, cy, o ) );
		const halfH = fontPx * 0.6;
		const boxAt = ( x, y ) => [ x - tw / 2, y - halfH, x + tw / 2, y + halfH ];
		const clashes = ( x, y ) => !!avoid && avoid.some( r => rectsOverlap( r, boxAt( x, y ) ) );
		if( covered || clashes( cx, cy ) )
		{
			const spot = uncoveredLabelSpot( text, pts, fontPx, coveredBy || [], bbox, [ cx, cy ], avoid );
			if( !spot )
				return;
			[ cx, cy ] = spot;
		}
		if( avoid )
			avoid.push( boxAt( cx, cy ) );

		ctx.fillStyle = color;
		ctx.textAlign = 'center';
		ctx.textBaseline = 'middle';
		ctx.fillText( text, cx, cy );
	}

	function rectsOverlap( a, b )
	{
		return a[ 0 ] < b[ 2 ] && b[ 0 ] < a[ 2 ] && a[ 1 ] < b[ 3 ] && b[ 1 ] < a[ 3 ];
	}

	// Just inside the top edge first -- the conventional place for a frame's
	// caption, and where the eye goes looking for it -- then bottom, left and
	// right. A spot counts only if the whole text box sits inside this slice
	// and clear of everything drawn over it (and of the labels in `avoid`).
	// If no spot is clean (a band thinner than the text), the top one is still
	// a far better guess than the centroid, which is guaranteed to be covered
	// -- except when the clash is with another LABEL: then the name is left
	// out rather than printed over it.
	function uncoveredLabelSpot( text, pts, fontPx, coveredBy, [ minX, minY, maxX, maxY ], [ cx, cy ], avoid )
	{
		const tw = ctx.measureText( text ).width;
		const inset = fontPx * 0.4;
		const halfH = fontPx * 0.6;
		const candidates = [
			[ cx, minY + inset + halfH ],
			[ cx, maxY - inset - halfH ],
			[ minX + inset + tw / 2, cy ],
			[ maxX - inset - tw / 2, cy ],
		];
		for( const [ x, y ] of candidates )
		{
			const corners = [
				[ x - tw / 2, y - halfH ], [ x + tw / 2, y - halfH ],
				[ x + tw / 2, y + halfH ], [ x - tw / 2, y + halfH ],
			];
			const fits = corners.every( ( [ px, py ] ) =>
				pointInPolygon( px, py, pts ) && !coveredBy.some( o => pointInPolygon( px, py, o ) ) );
			const clear = !avoid || !avoid.some( r => rectsOverlap( r, [ x - tw / 2, y - halfH, x + tw / 2, y + halfH ] ) );
			if( fits && clear )
				return [ x, y ];
		}
		if( avoid && avoid.some( r => rectsOverlap( r, [ candidates[ 0 ][ 0 ] - tw / 2, candidates[ 0 ][ 1 ] - halfH, candidates[ 0 ][ 0 ] + tw / 2, candidates[ 0 ][ 1 ] + halfH ] ) ) )
			return null;
		return candidates[ 0 ];
	}

	// Two passes, and hidden slices are drawn as a dashed OUTLINE with no
	// fill. Both details matter: a hidden slice is often a big one covering
	// the whole stage (that's usually why it's being hidden), so if it were
	// filled -- or drawn after the visible ones -- it would paint straight
	// over everything underneath and hiding it would reveal nothing.
	ctx.save();
	ctx.setLineDash( [ 6 * devicePixelRatio, 5 * devicePixelRatio ] );
	ctx.strokeStyle = STAGE.hiddenEdge;
	ctx.lineWidth = 1.5 * devicePixelRatio;
	const hiddenLabels = [];
	// V delovnem pogledu po meri (zunaj strani Views) slicev zunaj pogleda
	// sploh ne risemo: pri urejanju sekvenc jih ne potrebujes. Na strani Views
	// ostanejo crtkani, ker jih tam dodajas.
	const dropOutside = state.mode !== 'views' && !!activeViewObject();
	for( const s of slices )
	{
		if( !isHidden( s ) || dropOutside )
			continue;
		const pts = transformedVertices( s );
		if( !pts )
			continue;
		tracePath( pts );
		ctx.stroke();
		if( showsLabel( s ) )
			labelSlice( s, pts, STAGE.hiddenLabel, null, 500, hiddenLabels );
	}
	ctx.restore();

	// Biggest first, so a smaller slice nested inside a bigger one (e.g.
	// three concentric squares) always draws last -- on top -- instead of
	// being painted over by whichever slice happened to sit later in
	// Resolume's Advanced Output XML.
	const ordered = visibleSlicesBigToSmall( slices );
	ordered.forEach( ( { s, pts }, i ) => {
		// While the BPM preview plays, each slice is lit by the plugin's own
		// envelope (0..1) instead of plain on/off; stopped, it is the
		// selected step exactly as before.
		const gate = previewOpacity && !dirMode ? ( previewOpacity.get( s.sliceName ) || 0 ) : ( activeNames.has( s.sliceName ) ? 1 : 0 );
		const isOn = gate >= 0.5;

		tracePath( pts );
		ctx.fillStyle = gate >= 1 ? STAGE.on : gate <= 0 ? unlitPanelFill() : mixColour( STAGE.off, STAGE.on, gate );
		ctx.fill();
		// A wide dark stroke first keeps neighbours apart, then a hairline
		// edge in the slice's own state so an unlit slice still has a shape.
		ctx.strokeStyle = STAGE.gap;
		ctx.lineWidth = 3 * devicePixelRatio;
		ctx.stroke();
		ctx.save();
		ctx.clip();
		ctx.strokeStyle = isOn ? STAGE.onEdge : STAGE.offEdge;
		ctx.lineWidth = 2 * devicePixelRatio;
		ctx.stroke();
		ctx.restore();

		// Everything after this one in draw order paints over it.
		const coveredBy = ordered.slice( i + 1 ).map( e => e.pts );
		// In Directions the arrow is the label; the name is in the hover
		// tag and the panel's readout.
		if( showsLabel( s ) && !dirMode )
			labelSlice( s, pts, isOn ? STAGE.labelOn : STAGE.labelOff, coveredBy, isOn ? 700 : 500 );
		if( isOn )
			litNames.push( s.sliceName );
	} );

	// The box being dragged, and what it has caught so far -- in white, the
	// canvas's selection colour, because until release it IS a selection.
	if( box && box.active )
	{
		const caught = new Set( boxCaught( box, box.action === 'hide' ) );
		ctx.save();
		ctx.strokeStyle = STAGE.select;
		ctx.lineWidth = 2 * devicePixelRatio;
		ctx.setLineDash( [ 6 * devicePixelRatio, 4 * devicePixelRatio ] );
		for( const s of slices )
		{
			if( !caught.has( s.sliceName ) )
				continue;
			const pts = transformedVertices( s );
			if( !pts )
				continue;
			tracePath( pts );
			ctx.stroke();
		}
		ctx.setLineDash( [] );
		ctx.lineWidth = 1.5 * devicePixelRatio;
		ctx.fillStyle = STAGE.selectFill;
		const { x0, y0, x1, y1 } = box;
		ctx.fillRect( x0, y0, x1 - x0, y1 - y0 );
		ctx.strokeRect( x0, y0, x1 - x0, y1 - y0 );
		ctx.restore();
		readoutOverride = boxReadout( box, [ ...caught ] );
	}
	drawFactoryGrid();
	if( dirMode )
	{
		drawDirections( ordered );
		renderDirectionReadout();
	}
	else
	{
		drawMonitorPlayhead( ordered );
	}
	if( ( labelMode === 'hover' || dirMode ) && hoverSliceName && !paint && !box && !( dirMode && dirUi.box ) )
		drawHoverTag( hoverSliceName );
	renderStageReadout( seq, litNames );
}

// The line under the wall: what this step lights, and what is under the
// pointer -- by name, because a thin slice on a small window has no room for
// its canvas label and the readout is then the only place its name appears.
let hoverSliceName = null;
// While a box or a step drag is held, the readout says what letting go will
// do instead. Set by those gestures, cleared when they end.
let readoutOverride = null;

function escapeHtml( t )
{
	return String( t ).replace( /[&<>"]/g, c => ( { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' } )[ c ] );
}

function renderStageReadout( seq, litNames )
{
	const el = document.getElementById( 'stageReadout' );
	if( readoutOverride )
	{
		el.innerHTML = readoutOverride;
		return;
	}
	if( !seq )
	{
		el.textContent = '';
		return;
	}
	const esc = escapeHtml;
	const step = `Step ${ state.currentStep + 1 }`;
	const lit = litNames.length === 0
		? 'lights nothing'
		: `lights <b>${ litNames.map( esc ).join( ', ' ) }</b>`;
	const hover = hoverSliceName ? ` · pointer on <b>${ esc( hoverSliceName ) }</b>` : '';
	const outside = namesOutsideView( seq.steps[ state.currentStep ] || [] );
	const warn = outside.length > 0
		? ` · <b>${ outside.length }</b> ${ outsideViewWord() } here: ${ outside.map( esc ).join( ', ' ) }`
		: '';
	el.innerHTML = `${ step } ${ lit }${ warn }${ hover }`;
}

function mixColour( from, to, t )
{
	const a = parseInt( from.slice( 1 ), 16 ), b = parseInt( to.slice( 1 ), 16 );
	const ch = ( v, shift ) => ( v >> shift ) & 255;
	const mix = shift => Math.round( ch( a, shift ) + ( ch( b, shift ) - ch( a, shift ) ) * t );
	return `rgb(${ mix( 16 ) }, ${ mix( 8 ) }, ${ mix( 0 ) })`;
}

function hitTestSlice( mouseX, mouseY )
{
	// Reverse of render()'s draw order: smallest/topmost slice first, so
	// clicking inside a small slice nested in a bigger one selects the
	// small one, matching what's actually drawn on top.
	// Na strani Views so klikljivi tudi skriti slici: klik jih vrne v pogled.
	const ordered = visibleSlicesBigToSmall( projectSlices(), state.mode === 'views' );
	for( let i = ordered.length - 1; i >= 0; --i )
	{
		const { s, pts } = ordered[ i ];
		if( pointInPolygon( mouseX, mouseY, pts ) )
			return s;
	}
	return null;
}

// Scaled by the canvas's ACTUAL backing-store-to-CSS ratio, not by
// devicePixelRatio alone: whenever the layout changes the canvas's CSS size
// without a window resize (the step bar growing a scrollbar once a long
// sequence fills it), the two differ until the next resizeCanvas(), and every
// click landed tens of pixels off -- a slice near the edge got missed entirely.
function canvasPoint( ev )
{
	const rect = canvas.getBoundingClientRect();
	const sx = rect.width > 0 ? canvas.width / rect.width : devicePixelRatio;
	const sy = rect.height > 0 ? canvas.height / rect.height : devicePixelRatio;
	return [
		( ev.clientX - rect.left ) * sx,
		( ev.clientY - rect.top ) * sy,
	];
}

// ---------------------------------------------------------------------------
// Sequence mode: click and paint-drag
//
// Mouse-down on a slice toggles it in the current step, and dragging on across
// other slices sets each of them to the SAME state the first one went to --
// so one stroke lights a whole row, or clears it, without toggling back the
// ones it already passed. The whole stroke is one undo step.
//
// Auto-advance (a tick in the step bar): a stroke that turned slices ON moves
// to the next step afterwards, appending an empty one at the end -- the
// "click the slices in order" way of drawing a chase. A stroke that turned
// slices OFF stays put, because that is a correction, not the next frame.
// ---------------------------------------------------------------------------

let paint = null;// { seq, step, on, touched: Set }

function paintSlice( s )
{
	if( !paint || paint.touched.has( s.sliceName ) )
		return;
	paint.touched.add( s.sliceName );
	const stepSlices = paint.seq.steps[ paint.step ];
	const idx = stepSlices.indexOf( s.sliceName );
	if( paint.on && idx < 0 )
		stepSlices.push( s.sliceName );
	else if( !paint.on && idx >= 0 )
		stepSlices.splice( idx, 1 );
	else
		return;
	captureAnchors( paint.seq );
	render();
	renderStepBar();// the step's fill bar follows the stroke
	scheduleSave();
}

function endPaint()
{
	if( !paint )
		return;
	const done = paint;
	paint = null;
	if( done.on && autoAdvanceEnabled() && done.seq === currentSequence() )
	{
		// Still inside the gesture, so an appended step is part of the same
		// undo step as the slices that caused it.
		if( state.currentStep >= done.seq.steps.length - 1 )
		{
			done.seq.steps.push( [] );
			captureAnchors( done.seq );
			scheduleSave();
		}
		state.currentStep = Math.min( state.currentStep + 1, done.seq.steps.length - 1 );
		renderStepBar();
		render();
	}
	endUndoGesture();
	renderSequenceList();
}

canvas.addEventListener( 'mousedown', ( ev ) => {
	if( ( state.mode !== 'sequences' && state.mode !== 'views' ) || ev.button !== 0 )
		return;
	const [ mouseX, mouseY ] = canvasPoint( ev );
	const hit = hitTestSlice( mouseX, mouseY );
	if( state.mode === 'views' )
	{
		// Views: klik doda slice izbranemu pogledu ali ga odvzame (v All ga
		// skrije pred vsemi plugini). Okvir na praznem delu naredi isto za
		// vse ujete slice, kot skupina.
		ev.preventDefault();
		if( hit )
			setSliceHidden( hit.sliceName, !isHidden( hit ) );
		else
			box = { x0: mouseX, y0: mouseY, x1: mouseX, y1: mouseY, active: false, action: 'hide' };
		return;
	}
	if( !hit )
	{
		// Empty canvas: a box. It only becomes one once it has moved, so a
		// click on the background still does nothing at all.
		ev.preventDefault();
		box = { x0: mouseX, y0: mouseY, x1: mouseX, y1: mouseY, active: false, action: boxActionFor( ev ) };
		return;
	}
	const seq = currentSequence();
	if( !seq )
		return;
	ev.preventDefault();// no text selection while dragging across the page
	ensureStepArray( seq, state.currentStep );
	beginUndoGesture();
	paint = {
		seq,
		step: state.currentStep,
		on: seq.steps[ state.currentStep ].indexOf( hit.sliceName ) < 0,
		touched: new Set(),
		last: [ mouseX, mouseY ],
	};
	paintSlice( hit );
} );

canvas.addEventListener( 'mousemove', ( ev ) => {
	if( state.mode !== 'sequences' && state.mode !== 'views' && state.mode !== 'factory' && state.mode !== 'directions' )
		return;
	const [ mouseX, mouseY ] = canvasPoint( ev );
	if( paint )
	{
		// mousemove fires every few pixels at best, and a fast stroke used to
		// jump straight over the slices between two events. Walk the segment
		// since the last event in small steps and paint everything it
		// crosses, so a stroke lights exactly the slices it was drawn across.
		const [ lx, ly ] = paint.last || [ mouseX, mouseY ];
		const n = Math.min( 400, Math.ceil( Math.hypot( mouseX - lx, mouseY - ly ) / ( 3 * devicePixelRatio ) ) );
		for( let k = 1; k <= n; ++k )
		{
			const hit = hitTestSlice( lx + ( mouseX - lx ) * k / n, ly + ( mouseY - ly ) * k / n );
			if( hit )
				paintSlice( hit );
		}
		paint.last = [ mouseX, mouseY ];
		return;
	}
	const hit = hitTestSlice( mouseX, mouseY );
	const name = hit ? hit.sliceName : null;
	const moved = ( labelMode === 'hover' || state.mode === 'directions' ) && name !== null;
	hoverPoint = [ mouseX, mouseY ];
	if( name !== hoverSliceName || moved )
	{
		const changed = name !== hoverSliceName;
		hoverSliceName = name;
		if( changed )
			updateCanvasCursor();
		if( !box )
		{
			// The hover tag follows the pointer, so it redraws on every move;
			// once per frame at most.
			if( changed )
				render();
			else
				scheduleRender();
		}
	}
} );

canvas.addEventListener( 'mouseleave', () => {
	hoverPoint = null;
	if( hoverSliceName === null )
		return;
	hoverSliceName = null;
	if( ( state.mode === 'sequences' || state.mode === 'views' || state.mode === 'factory' || state.mode === 'directions' ) && !box )
		render();
} );

// On window, so releasing the button outside the canvas still ends the stroke.
window.addEventListener( 'mouseup', () => endPaint() );

// ---------------------------------------------------------------------------
// Sequence mode: box select
//
// A drag that starts on EMPTY canvas draws a box (a drag that starts on a
// slice is still the paint stroke above). On release, the slices it caught are
//   no modifier  switched, each one: lit ones go off, unlit ones come on
//   ⇧            lit
//   ⌘ / Ctrl     turned off
//   ⌥            hidden -- or, when every one of them is already hidden, shown
// in the current step. Modifiers are read at RELEASE, so one can be pressed
// mid-drag; when several are held, ⌥ beats ⌘/Ctrl beats ⇧. The readout under
// the step bar says which, and how many, while the box is held.
//
// A slice counts as caught when its CENTRE is inside the box -- the same rule
// as the Pixelmap lasso, for the same reason: brushing across the edge of a
// big slice must not drag it in. Hidden slices are only caught by ⌥, the one
// action that means anything for them.
//
// ⌥ hides as a group rather than flipping each slice: a box over a region
// that is half hidden must not show one half while hiding the other on the
// live wall. Hiding stays purely a visibility flag; it never touches a step.
//
// One gesture is one undo step, and a box that only lit slices advances like
// a paint stroke that only lit slices (Auto-advance).
// ---------------------------------------------------------------------------

let box = null;// { x0, y0, x1, y1, active, action } in canvas pixels

function boxActionFor( ev )
{
	// Na strani Views okvir vedno pomeni vidnost.
	if( state.mode === 'views' || ev.altKey )
		return 'hide';
	if( ev.metaKey || ev.ctrlKey )
		return 'off';
	if( ev.shiftKey )
		return 'on';
	return 'toggle';
}

function boxCaught( b, includeHidden )
{
	const minX = Math.min( b.x0, b.x1 ), maxX = Math.max( b.x0, b.x1 );
	const minY = Math.min( b.y0, b.y1 ), maxY = Math.max( b.y0, b.y1 );
	const caught = [];
	for( const s of projectSlices() )
	{
		if( !includeHidden && isHidden( s ) )
			continue;
		const pts = transformedVertices( s );
		if( !pts )
			continue;
		const [ cx, cy ] = polygonCentroid( pts );
		if( cx >= minX && cx <= maxX && cy >= minY && cy <= maxY )
			caught.push( s.sliceName );
	}
	return caught;
}

function boxReadout( b, caught )
{
	const n = caught.length;
	const slices = `${ n } slice${ n === 1 ? '' : 's' }`;
	let what;
	if( n === 0 )
		what = 'Box catches no slice centre yet';
	else if( b.action === 'hide' )
		what = caught.some( name => !isHiddenName( name ) ) ? `Release to hide <b>${ slices }</b>` : `Release to show <b>${ slices }</b>`;
	else if( !currentSequence() )
		what = 'No sequence to edit — ⌥ hides or shows';
	else if( b.action === 'on' )
		what = `Release to light <b>${ slices }</b> in step ${ state.currentStep + 1 }`;
	else if( b.action === 'off' )
		what = `Release to turn off <b>${ slices }</b> in step ${ state.currentStep + 1 }`;
	else
		what = `Release to switch <b>${ slices }</b> in step ${ state.currentStep + 1 }`;
	return `${ what } · ⇧ light · ⌘ off · ⌥ hide · Esc cancels`;
}

// Applies one box. Returns true when it changed anything. Every write goes
// through scheduleSave(), i.e. the same never-loaded guard as every other edit.
function applyBoxAction( action, names )
{
	const p = project();
	if( !p || names.length === 0 )
		return false;

	if( action === 'hide' )
	{
		// In the active view, like the eye: All hides, a custom view takes
		// the slices out of (or puts them back into) its visible list.
		const hide = names.some( name => !isHiddenName( name ) );
		if( !setNamesHidden( names, hide ) )
			return false;
		afterVisibilityEdit();
		return true;
	}

	const seq = currentSequence();
	if( !seq )
		return false;
	ensureStepArray( seq, state.currentStep );
	const step = seq.steps[ state.currentStep ];
	let turnedOn = 0, turnedOff = 0;
	for( const name of names )
	{
		const idx = step.indexOf( name );
		const want = action === 'on' ? true : action === 'off' ? false : idx < 0;
		if( want && idx < 0 )
		{
			step.push( name );
			++turnedOn;
		}
		else if( !want && idx >= 0 )
		{
			step.splice( idx, 1 );
			++turnedOff;
		}
	}
	if( turnedOn === 0 && turnedOff === 0 )
		return false;

	beginUndoGesture();
	captureAnchors( seq );
	scheduleSave();
	if( turnedOn > 0 && turnedOff === 0 && autoAdvanceEnabled() )
	{
		if( state.currentStep >= seq.steps.length - 1 )
		{
			seq.steps.push( [] );
			captureAnchors( seq );
			scheduleSave();
		}
		state.currentStep = Math.min( state.currentStep + 1, seq.steps.length - 1 );
	}
	endUndoGesture();
	renderStepBar();
	renderSequenceList();
	render();
	return true;
}

function endBox( apply, ev )
{
	const b = box;
	box = null;
	readoutOverride = null;
	if( b && b.active && apply )
	{
		if( ev )
			b.action = boxActionFor( ev );
		applyBoxAction( b.action, boxCaught( b, b.action === 'hide' ) );
	}
	render();
}

window.addEventListener( 'mousemove', ( ev ) => {
	if( !box )
		return;
	const [ x, y ] = canvasPoint( ev );
	box.x1 = x;
	box.y1 = y;
	box.action = boxActionFor( ev );
	if( !box.active && Math.hypot( x - box.x0, y - box.y0 ) < kLassoThresholdPx * devicePixelRatio )
		return;
	box.active = true;
	scheduleRender();
} );

window.addEventListener( 'mouseup', ( ev ) => {
	if( box )
		endBox( true, ev );
} );

// A modifier pressed or released mid-drag changes what the box will do; say
// so now rather than only on release.
function boxModifierChanged( ev )
{
	if( !box || !box.active )
		return;
	const action = boxActionFor( ev );
	if( action !== box.action )
	{
		box.action = action;
		scheduleRender();
	}
}
window.addEventListener( 'keydown', boxModifierChanged );
window.addEventListener( 'keyup', boxModifierChanged );

const kAutoAdvanceKey = 'chaserEditor.autoAdvance';

function autoAdvanceEnabled()
{
	return !!document.getElementById( 'autoAdvanceCheckbox' ).checked;
}

// A per-viewer convenience, so localStorage is the right home: it is not part
// of the document, and it does not matter if a private window forgets it.
document.getElementById( 'autoAdvanceCheckbox' ).addEventListener( 'change', ( ev ) => {
	try
	{
		localStorage.setItem( kAutoAdvanceKey, ev.target.checked ? '1' : '0' );
	}
	catch ( e )
	{
		// Storage unavailable -- the tick still works for this session.
	}
} );

// ---------------------------------------------------------------------------
// Pixelmap mode: selection, lasso, logo drag & drop, mode switching
// ---------------------------------------------------------------------------

function setSelection( names )
{
	state.selection = names.slice();
	render();
	renderInspector();
}

// A drag only becomes a lasso once it has actually moved -- otherwise every
// click would be a zero-size lasso that deselects everything.
const kLassoThresholdPx = 4;
let dragStart = null;

canvas.addEventListener( 'mousedown', ( ev ) => {
	if( state.mode !== 'pixelmap' || ev.button !== 0 )
		return;
	const [ x, y ] = canvasPoint( ev );
	dragStart = { x, y, additive: ev.shiftKey, base: state.selection.slice() };
} );

canvas.addEventListener( 'mousemove', ( ev ) => {
	if( !dragStart )
		return;
	const [ x, y ] = canvasPoint( ev );
	if( !state.lasso && Math.hypot( x - dragStart.x, y - dragStart.y ) < kLassoThresholdPx * devicePixelRatio )
		return;
	state.lasso = { x0: dragStart.x, y0: dragStart.y, x1: x, y1: y };
	render();
} );

window.addEventListener( 'mouseup', ( ev ) => {
	if( !dragStart )
		return;
	const start = dragStart;
	const lasso = state.lasso;
	dragStart = null;
	state.lasso = null;

	if( lasso )
	{
		// A slice counts as caught when its CENTRE is inside the box, not when
		// it merely overlaps -- brushing past the edge of a big slice should
		// not drag it into the selection.
		const minX = Math.min( lasso.x0, lasso.x1 );
		const maxX = Math.max( lasso.x0, lasso.x1 );
		const minY = Math.min( lasso.y0, lasso.y1 );
		const maxY = Math.max( lasso.y0, lasso.y1 );
		const caught = [];
		for( const s of projectSlices() )
		{
			if( isHidden( s ) )
				continue;
			const pts = transformedVertices( s );
			if( !pts )
				continue;
			const [ cx, cy ] = polygonCentroid( pts );
			if( cx >= minX && cx <= maxX && cy >= minY && cy <= maxY )
				caught.push( s.sliceName );
		}
		const names = start.additive
			? [ ...new Set( start.base.concat( caught ) ) ]
			: caught;
		setSelection( names );
		return;
	}

	// Plain click. Only counts when the mouse went down on the canvas too, so
	// a drag that ends over the sidebar doesn't clear the selection.
	if( ev.target !== canvas )
		return;
	const [ x, y ] = canvasPoint( ev );
	const hit = hitTestSlice( x, y );
	if( !hit )
	{
		setSelection( start.additive ? start.base : [] );
		return;
	}
	if( start.additive )
	{
		const names = start.base.slice();
		const idx = names.indexOf( hit.sliceName );
		if( idx >= 0 ) names.splice( idx, 1 );
		else names.push( hit.sliceName );
		setSelection( names );
	}
	else
	{
		setSelection( [ hit.sliceName ] );
	}
} );

// Drop a .png/.jpg anywhere on the canvas to give the selected slices a logo
// (or, with nothing selected, every slice via the defaults).
//
// Registered on WINDOW, not on the canvas. A file dropped anywhere a page
// doesn't handle makes the browser navigate to it, and in the WKWebView app
// that means the editor is replaced by the bare image with no way back except
// relaunching -- so every drop has to be swallowed, including the ones aimed
// at the sidebar, the toolbar, or the wrong mode.
window.addEventListener( 'dragover', ( ev ) => {
	if( !hasFiles( ev ) )
		return;
	ev.preventDefault();
	ev.dataTransfer.dropEffect = state.mode === 'pixelmap' ? 'copy' : 'none';
} );

window.addEventListener( 'drop', async ( ev ) => {
	if( !hasFiles( ev ) )
		return;
	ev.preventDefault();

	if( state.mode !== 'pixelmap' )
	{
		// Swallowed on purpose above; say why, or dropping a logo in the wrong
		// mode looks exactly like the feature being broken.
		uiAlert( 'Logos belong to the pixelmap. Switch to Pixelmap mode, then drop the image again.' );
		return;
	}

	const file = ev.dataTransfer.files && ev.dataTransfer.files[ 0 ];
	if( !file )
		return;

	// Dropping ONTO a slice targets that slice, which is what the gesture
	// looks like it should do; dropping on empty space keeps whatever is
	// already selected.
	if( ev.target === canvas )
	{
		const [ x, y ] = canvasPoint( ev );
		const hit = hitTestSlice( x, y );
		if( hit && state.selection.indexOf( hit.sliceName ) < 0 )
			setSelection( [ hit.sliceName ] );
	}

	const name = await uploadLogoFile( file );
	if( name )
		applyLogoName( name );
} );

// dataTransfer.types is the only thing readable during a drag -- the files
// themselves are withheld until the drop. Checking it keeps the handler from
// eating ordinary in-page drags (text selection, the step buttons).
function hasFiles( ev )
{
	const types = ev.dataTransfer && ev.dataTransfer.types;
	return !!types && Array.prototype.indexOf.call( types, 'Files' ) >= 0;
}

const kModes = [
	[ 'sequences', 'modeSequencesBtn' ],
	[ 'views', 'modeViewsBtn' ],
	[ 'factory', 'modeFactoryBtn' ],
	[ 'directions', 'modeDirectionsBtn' ],
	[ 'envelopes', 'modeEnvelopesBtn' ],
	[ 'pixelmap', 'modePixelmapBtn' ],
];

function setMode( mode )
{
	if( !kModes.some( m => m[ 0 ] === mode ) )
		mode = 'sequences';
	if( mode !== state.mode )
		stopPlay();// it animates a step bar that the next mode may not show
	state.mode = mode;
	applyViewForMode();
	renderViewControls();// leca in seznam pokazeta pogled, ki velja zdaj
	// One class per mode on body is the whole switch (style.css): which right
	// panel, which bottom bar, which canvas. No DOM is rebuilt, so every
	// mode keeps its scroll positions and selections.
	for( const [ m, id ] of kModes )
	{
		document.body.classList.toggle( `${ m }-mode`, m === mode );
		const btn = document.getElementById( id );
		btn.classList.toggle( 'current', m === mode );
		btn.setAttribute( 'aria-pressed', m === mode ? 'true' : 'false' );
	}
	if( box )
		endBox( false );
	closeEnvelopeMenu();
	closeDirectionMenu();
	dirUi.box = null;
	hoverSliceName = null;
	renderPixelmapToolbar();
	renderInspector();
	// Views do not apply in Pixelmap (always All), so the lists that count
	// visible slices follow the mode.
	renderSliceList();
	renderSequenceList();
	renderStepBar();
	renderDirectionsPanel();
	if( mode === 'envelopes' )
	{
		renderEnvelopeList();
		renderAnchorFields();
		resizeEnvCanvas();
	}
	computeTransform();
	renderZoomControls();// each mode keeps its own zoom
	updateCanvasCursor();
	render();
}

function renderPixelmapToolbar()
{
	const pm = pixelmapState();
	if( !pm )
		return;

	document.getElementById( 'viewSelect' ).value = pm.view;

	// Pogled pixelmapa: All + pogledi projekta. Ime, ki ga ni vec, kaze All.
	const p = project();
	const viewSel = document.getElementById( 'pixelmapViewSelect' );
	viewSel.innerHTML = '';
	for( const name of [ '' ].concat( p ? p.views.map( v => v.name ) : [] ) )
	{
		const opt = document.createElement( 'option' );
		opt.value = name;
		opt.textContent = name || 'All';
		viewSel.appendChild( opt );
	}
	viewSel.value = activeViewObject() ? pixelmapViewName( p ) : '';

	// The screen picker only exists because an Output map can be several
	// screens, each with its own resolution and its own coordinate space. With
	// one screen it is noise, so it hides itself.
	const screens = pixelmapScreens();
	const wrap = document.getElementById( 'screenSelectWrap' );
	const select = document.getElementById( 'screenSelect' );
	const show = pm.view === 'output' && screens.length > 1;
	wrap.style.display = show ? '' : 'none';
	if( show )
	{
		select.innerHTML = '';
		for( const sc of screens )
		{
			const opt = document.createElement( 'option' );
			opt.value = sc.name;
			opt.textContent = sc.name || '(unnamed screen)';
			select.appendChild( opt );
		}
		const current = currentScreen();
		select.value = current ? current.name : '';
	}
}

for( const [ m, id ] of kModes )
	document.getElementById( id ).addEventListener( 'click', () => setMode( m ) );

// Pogled pixelmapa je del dokumenta (odloca o izvozu), zato gre skozi
// scheduleSave(): undo, Hold in varovalka za nikoli nalozeno stanje veljajo.
document.getElementById( 'pixelmapViewSelect' ).addEventListener( 'change', ( ev ) => {
	const pm = pixelmapState();
	if( !pm )
		return;
	if( ev.target.value )
		pm.sliceView = ev.target.value;
	else
		delete pm.sliceView;
	state.selection = state.selection.filter( n => !isHiddenName( n ) );
	renderPixelmapToolbar();
	renderInspector();
	renderExportInfo();
	render();
	scheduleSave();
} );

document.getElementById( 'viewSelect' ).addEventListener( 'change', ( ev ) => {
	const pm = pixelmapState();
	if( !pm )
		return;
	pm.view = ev.target.value === 'output' ? 'output' : 'input';
	renderPixelmapToolbar();
	resetView( 'pixelmap' );// another map, another rect
	computeTransform();
	render();
	renderInspector();
	scheduleSave();
} );

document.getElementById( 'screenSelect' ).addEventListener( 'change', ( ev ) => {
	const pm = pixelmapState();
	if( !pm )
		return;
	pm.screen = ev.target.value;
	resetView( 'pixelmap' );
	computeTransform();
	render();
	scheduleSave();
} );

// A prompt rather than a folder picker: WKWebView has no directory chooser.
// null (Cancel) and '' (OK on an empty field = the default folder) mean
// different things here, which is why uiPrompt keeps them apart.
document.getElementById( 'setFolderBtn' ).addEventListener( 'click', async () => {
	const pm = pixelmapState();
	if( !pm )
		return;
	const answer = await uiPrompt(
		'Folder to save pixelmaps into:\n\n(leave empty for ~/Documents/Resolume Arena/Pixelmaps)',
		pm.folder || ''
	);
	if( answer === null || !pixelmapState() )
		return;
	pixelmapState().folder = answer.trim();
	renderExportInfo();
	scheduleSave();
} );

document.getElementById( 'savePixelmapBtn' ).addEventListener( 'click', () => exportPixelmap() );

// The box is `direction: rtl` so a long path truncates at its START and the
// folder name stays visible. Putting the path straight into an RTL box also
// reorders it, though: the bidi algorithm moves the leading "~/" (neutral
// characters) to the far end, which rendered as "Documents/…/Pixelmaps/~".
// An isolated LTR <bdi> keeps the path's own order while the RTL box still
// decides which end gets clipped.
function renderExportInfo()
{
	const pm = pixelmapState();
	const path = pm && pm.folder ? pm.folder : '~/Documents/Resolume Arena/Pixelmaps';
	const box = document.getElementById( 'exportInfo' );
	const text = document.createElement( 'bdi' );
	text.dir = 'ltr';
	text.textContent = path;
	box.replaceChildren( text );
	box.title = path;
}

// ---------------------------------------------------------------------------
// Views
//
// The hidden list was always one view of the wall; now there can be more. The
// implicit "All" is that hidden list, unchanged in meaning and on disk
// (hiddenSlices). A custom view is a name plus the slices VISIBLE in it --
// the plugins' own shape -- so a slice that arrives with a Refresh is visible
// in All (nobody hid it) and in no custom view (nobody put it there): a view
// built for the left wing must not grow a new centre slice behind your back.
//
// The eye in the slice list toggles the ACTIVE view, and the canvas draws the
// active view (slices outside it like hidden ones). Hiding still never edits a
// sequence, in any view.
//
// The plugins (Random, Outliner, Tiler) pick a view BY NAME, so a rename makes
// every instance on the old name fall back to All -- the prompts say so.
// ---------------------------------------------------------------------------

function normaliseViews( raw )
{
	if( !Array.isArray( raw ) )
		return [];
	const seen = new Set();
	const out = [];
	for( const v of raw )
	{
		if( !v || typeof v.name !== 'string' || !v.name.trim() || seen.has( v.name ) || v.name === 'All' )
			continue;
		seen.add( v.name );
		out.push( { name: v.name, slices: Array.isArray( v.slices ) ? v.slices.filter( n => typeof n === 'string' ) : [] } );
	}
	return out;
}

function uniqueViewName( base, except )
{
	const p = project();
	const taken = new Set( ( p ? p.views : [] ).filter( v => v !== except ).map( v => v.name ) );
	// "All" is the plugins' entry 0; a custom view by that name could never be
	// told apart from it in the editor.
	const isFree = n => n && n !== 'All' && !taken.has( n );
	if( isFree( base ) )
		return base;
	for( let i = 2; ; ++i )
	{
		const candidate = `${ base || 'View' } ${ i }`;
		if( isFree( candidate ) )
			return candidate;
	}
}

const kLensKey = 'chaserEditor.lensViews';

function viewExists( name )
{
	const p = project();
	return !!name && !!p && p.views.some( v => v.name === name );
}

// Delovni pogled si zapomni za vsak projekt posebej, v localStorage: je
// udobje gledalca (kot zoom ali imena na steni), ne del dokumenta, zato ga ne
// pise v ChaserProjects.json in ga undo ne vraca.
function storeLensView()
{
	const p = project();
	if( !p )
		return;
	try
	{
		const map = JSON.parse( localStorage.getItem( kLensKey ) || '{}' ) || {};
		if( state.lensView )
			map[ p.name ] = state.lensView;
		else
			delete map[ p.name ];
		localStorage.setItem( kLensKey, JSON.stringify( map ) );
	}
	catch ( e )
	{
		// zasebno okno ali blokiran storage: pogled velja le do ponovnega zagona
	}
}

function storedLensView()
{
	const p = project();
	if( !p )
		return '';
	try
	{
		const map = JSON.parse( localStorage.getItem( kLensKey ) || '{}' ) || {};
		return typeof map[ p.name ] === 'string' ? map[ p.name ] : '';
	}
	catch ( e )
	{
		return '';
	}
}

// Kateri pogled velja v trenutnem nacinu; imena, ki jih ni vec, padejo na All.
function applyViewForMode()
{
	if( !viewExists( state.pageView ) )
		state.pageView = '';
	if( !viewExists( state.lensView ) )
		state.lensView = '';
	state.activeView = state.mode === 'views' ? state.pageView : state.lensView;
}

// Nov ali zamenjan projekt: stran Views zacne na All, delovni pogled pa je
// tisti, ki si ga je ta projekt zapomnil.
function resetViewsForProject()
{
	state.pageView = '';
	state.lensView = storedLensView();
	applyViewForMode();
}

function setActiveView( name )
{
	const p = project();
	const valid = p && p.views.some( v => v.name === name ) ? name : '';
	let refit = false;
	if( state.mode === 'views' )
		state.pageView = valid;
	else
	{
		refit = state.lensView !== valid;
		state.lensView = valid;
		storeLensView();
	}
	state.activeView = valid;
	if( refit )
		resetView( state.mode );// platno se prilagodi slicem novega pogleda
	factoryUi.border = null;
	renderViewControls();
	renderSliceList();
	renderSequenceList();
	renderStepBar();
	render();
}

function renderViewControls()
{
	const select = document.getElementById( 'activeViewSelect' );
	const p = project();
	if( !select || !p )
		return;
	select.innerHTML = '';
	// Leca v kotu platna: "View: X", da je jasno, kaj izbira.
	const all = document.createElement( 'option' );
	all.value = '';
	all.textContent = 'View: All';
	select.appendChild( all );
	for( const v of p.views )
	{
		const opt = document.createElement( 'option' );
		opt.value = v.name;
		opt.textContent = `View: ${ v.name }`;
		select.appendChild( opt );
	}
	if( state.activeView && !p.views.some( v => v.name === state.activeView ) )
		state.activeView = '';
	select.value = state.activeView;
	const custom = !!state.activeView;
	const i = p.views.findIndex( v => v.name === state.activeView );
	document.getElementById( 'renameViewBtn' ).disabled = !custom;
	document.getElementById( 'deleteViewBtn' ).disabled = !custom;
	document.getElementById( 'moveViewUpBtn' ).disabled = !custom || i <= 0;
	document.getElementById( 'moveViewDownBtn' ).disabled = !custom || i >= p.views.length - 1;
	document.getElementById( 'duplicateViewBtn' ).disabled = false;
	renderViewList();
}

// Seznam pogledov na strani Views: All vedno prvi (ni ga mogoce izbrisati ali
// premakniti), nato pogledi po meri. Klik izbere, dvoklik preimenuje.
function renderViewList()
{
	const list = document.getElementById( 'viewList' );
	const p = project();
	if( !list || !p )
		return;
	list.innerHTML = '';
	const total = p.slices.length;
	const rows = [ { name: '', label: 'All', count: p.slices.filter( s => p.hiddenSlices.indexOf( s.sliceName ) < 0 ).length } ]
		.concat( p.views.map( v => ( { name: v.name, label: v.name, count: p.slices.filter( s => v.slices.indexOf( s.sliceName ) >= 0 ).length } ) ) );
	for( const r of rows )
	{
		const li = document.createElement( 'li' );
		li.className = 'sequence-row view-item' + ( r.name === state.activeView ? ' current' : '' );
		if( r.name === state.activeView )
			li.setAttribute( 'aria-current', 'true' );
		const name = document.createElement( 'span' );
		name.className = 'sequence-name';
		name.textContent = r.label;
		name.title = r.name ? 'Click to edit this view, double-click to rename' : 'Every slice the plugins see. Hiding a slice here hides it from every plugin.';
		const count = document.createElement( 'span' );
		count.className = 'step-count';
		count.innerHTML = `${ r.count }/${ total }<span class="unit"> slices</span>`;
		li.appendChild( name );
		li.appendChild( count );
		li.addEventListener( 'click', () => setActiveView( r.name ) );
		if( r.name )
			li.addEventListener( 'dblclick', () => renameView() );
		list.appendChild( li );
	}
	if( p.views.length === 0 )
	{
		const li = document.createElement( 'li' );
		li.className = 'empty-row';
		li.textContent = 'No views of your own yet. New makes one; Random, Outliner, Tiler and Sampler then offer it in their View list.';
		list.appendChild( li );
	}
}

{
	const select = document.getElementById( 'activeViewSelect' );
	select.addEventListener( 'change', () => setActiveView( select.value ) );
}

async function newView( duplicate )
{
	const p = project();
	if( !p )
		return;
	const from = activeViewObject();
	const base = duplicate ? `${ state.activeView || 'All' } copy` : `View ${ p.views.length + 1 }`;
	const name = await uiPrompt( duplicate
		? `Name for a copy of "${ state.activeView || 'All' }" (it starts with the same slices visible):`
		: 'New view name (it starts with every slice visible in All):', uniqueViewName( base ) );
	if( !name || !name.trim() || project() !== p )
		return;
	// A new view starts from what you are looking at in All (or, duplicated,
	// in the view it copies) -- never from nothing, which would be a blank
	// wall to click back together.
	const slices = from && duplicate
		? from.slices.slice()
		: p.slices.filter( s => p.hiddenSlices.indexOf( s.sliceName ) < 0 ).map( s => s.sliceName );
	const view = { name: uniqueViewName( name.trim() ), slices };
	const at = from ? p.views.indexOf( from ) + 1 : p.views.length;
	p.views.splice( at, 0, view );
	setActiveView( view.name );
	scheduleSave();
}

async function renameView()
{
	const p = project();
	const v = activeViewObject();
	if( !p || !v )
		return;
	const name = await uiPrompt( `Rename view:\n\nPlugin instances that use "${ v.name }" fall back to All until you pick the new name in Resolume.`, v.name );
	if( !name || name.trim() === v.name || project() !== p || p.views.indexOf( v ) < 0 )
		return;
	const oldName = v.name;
	v.name = uniqueViewName( name.trim(), v );
	if( state.lensView === oldName )
	{
		state.lensView = v.name;
		storeLensView();
	}
	if( state.pageView === oldName )
		state.pageView = v.name;
	if( p.pixelmap && p.pixelmap.sliceView === oldName )
		p.pixelmap.sliceView = v.name;
	state.activeView = v.name;
	renderViewControls();
	renderSliceList();
	scheduleSave();
}

async function deleteView()
{
	const p = project();
	const v = activeViewObject();
	if( !p || !v )
		return;
	if( !await uiConfirm( `Delete view "${ v.name }"?\n\nPlugin instances that use it fall back to All. No sequence changes. ⌘Z brings it back.`, { okLabel: 'Delete' } ) )
		return;
	const i = p.views.indexOf( v );
	if( project() !== p || i < 0 )
		return;
	p.views.splice( i, 1 );
	if( p.pixelmap && p.pixelmap.sliceView === v.name )
		delete p.pixelmap.sliceView;
	if( state.lensView === v.name )
	{
		state.lensView = '';
		storeLensView();
	}
	setActiveView( '' );
	scheduleSave();
}

function moveView( delta )
{
	const p = project();
	const v = activeViewObject();
	if( !p || !v )
		return;
	const i = p.views.indexOf( v );
	const to = i + delta;
	if( to < 0 || to >= p.views.length )
		return;
	p.views.splice( i, 1 );
	p.views.splice( to, 0, v );
	renderViewControls();
	scheduleSave();
}

document.getElementById( 'newViewBtn' ).addEventListener( 'click', () => newView( false ) );
document.getElementById( 'duplicateViewBtn' ).addEventListener( 'click', () => newView( true ) );
document.getElementById( 'renameViewBtn' ).addEventListener( 'click', () => renameView() );
document.getElementById( 'deleteViewBtn' ).addEventListener( 'click', () => deleteView() );
document.getElementById( 'moveViewUpBtn' ).addEventListener( 'click', () => moveView( -1 ) );
document.getElementById( 'moveViewDownBtn' ).addEventListener( 'click', () => moveView( +1 ) );

// Names a sequence lights that the active view does not show: in a custom
// view the slices outside it, in All the hidden ones. Those steps light
// nothing there, which is worth saying -- but it is never an error, and never
// edited away.
function namesOutsideView( names )
{
	const visible = new Set( visibleSlices().map( s => s.sliceName ) );
	return [ ...new Set( names ) ].filter( n => !visible.has( n ) );
}

function outsideViewWord()
{
	return state.activeView ? 'not in view' : 'hidden';
}

// ---------------------------------------------------------------------------
// Slice list
//
// Hiding is PURELY a visibility flag -- it must never edit the sequences. An
// earlier version also stripped the hidden slice out of every step, which
// meant "Hide all" silently wiped every sequence the user had built and
// unhiding could not bring them back. There is no need for it either: the
// plugins filter hidden slices out of their slice list, so a hidden name
// sitting in a step is simply never looked up. Hiding is fully reversible,
// and that's the point. Same for views.
// ---------------------------------------------------------------------------

function renderSliceList()
{
	const list = document.getElementById( 'sliceList' );
	list.innerHTML = '';

	const slices = projectSlices();
	const visible = slices.filter( s => !isHidden( s ) ).length;
	const countEl = document.getElementById( 'visibleCount' );
	const inView = !!activeViewObject();
	countEl.innerHTML = `${ visible }/${ slices.length }<span class="unit"> ${ inView ? 'in view' : 'shown' }</span>`;
	countEl.title = inView
		? `${ visible } of ${ slices.length } slices are in the view "${ state.activeView }"`
		: `${ visible } of ${ slices.length } slices visible to the plugins`;
	// Oko pomeni v All in v pogledu po meri dve razlicni stvari; naslov in
	// stavek pod njim to povesta, namesto da bi moral uporabnik vedeti.
	const title = document.getElementById( 'sliceSectionTitle' );
	if( title )
		title.textContent = inView ? `Slices in "${ state.activeView }"` : 'Slices in All';
	const meaning = document.getElementById( 'viewMeaning' );
	if( meaning )
		meaning.textContent = inView
			? `Open eye = in this view. Plugins with a View control (Random, Outliner, Tiler, Sampler) set to "${ state.activeView }" use only these slices. Click a slice on the wall or its eye to add or remove it.`
			: 'Closed eye = hidden from every plugin: never lit, and out of the way of the slices under it. Click a slice on the wall or its eye to hide or show it.';

	// Razdeljeno po zaslonih iz Advanced Outputa, ko jih je vec: cel zaslon
	// (npr. dva zaslona za live feed) se doda ali odvzame z enim klikom.
	const screenNames = [ ...new Set( slices.map( s => s.screenName || '' ) ) ];
	const grouped = screenNames.length > 1;
	let lastScreen = null;
	// Po zaslonih zdruzeno, tudi ce so slici v XML pomesani.
	const ordered = grouped ? screenNames.flatMap( sc => slices.filter( x => ( x.screenName || '' ) === sc ) ) : slices;

	ordered.forEach( ( s ) => {
		const screen = s.screenName || '';
		if( grouped && screen !== lastScreen )
		{
			lastScreen = screen;
			list.appendChild( screenRow( screen, slices.filter( x => ( x.screenName || '' ) === screen ), inView ) );
		}
		const li = document.createElement( 'li' );
		const hidden = isHidden( s );
		if( hidden )
			li.classList.add( 'hidden-slice' );
		if( grouped )
			li.classList.add( 'in-screen' );

		// Only the marker toggles. The whole row used to, and hiding a slice
		// is LIVE on the wall (the plugins drop it within a frame), so a stray
		// click while reading the list blacked out slices mid-show.
		const eye = document.createElement( 'button' );
		eye.className = 'eye';
		eye.innerHTML = iconHtml( hidden ? 'eye-off' : 'eye' );
		eye.title = inView
			? ( hidden ? 'Not in this view — click to add it' : 'In this view — click to take it out' )
			: ( hidden ? 'Hidden — click to show' : 'Visible — click to hide' );
		eye.setAttribute( 'aria-pressed', hidden ? 'false' : 'true' );
		eye.setAttribute( 'aria-label', `${ hidden ? 'Show' : 'Hide' } ${ s.sliceName }` );
		eye.addEventListener( 'click', () => setSliceHidden( s.sliceName, !hidden ) );

		const name = document.createElement( 'span' );
		name.className = 'slice-name';
		name.textContent = s.sliceName;
		name.title = s.sliceName;

		li.appendChild( eye );
		li.appendChild( name );
		// Said in words as well as struck through: a hidden slice is a state
		// of the wall, not a styling detail.
		if( hidden )
		{
			const stamp = document.createElement( 'span' );
			stamp.className = 'stamp';
			stamp.textContent = outsideViewWord();
			li.appendChild( stamp );
		}
		list.appendChild( li );
	} );
}

// Vrstica zaslona v seznamu slicev: oko velja za vse slice tega zaslona,
// kot skupina (ce je kateri viden, se vsi skrijejo, sicer se vsi pokazejo).
function screenRow( screen, members, inView )
{
	const li = document.createElement( 'li' );
	li.className = 'screen-row';
	const names = members.map( s => s.sliceName );
	const shown = members.filter( s => !isHidden( s ) ).length;
	const anyShown = shown > 0;
	const eye = document.createElement( 'button' );
	eye.className = 'eye';
	eye.innerHTML = iconHtml( anyShown ? 'eye' : 'eye-off' );
	const label = screen || 'Screen';
	eye.title = inView
		? ( anyShown ? `Take every slice of ${ label } out of this view` : `Add every slice of ${ label } to this view` )
		: ( anyShown ? `Hide every slice of ${ label } from all plugins` : `Show every slice of ${ label }` );
	eye.setAttribute( 'aria-label', eye.title );
	eye.setAttribute( 'aria-pressed', anyShown ? 'true' : 'false' );
	eye.addEventListener( 'click', () => {
		if( setNamesHidden( names, anyShown ) )
			afterVisibilityEdit();
	} );
	const name = document.createElement( 'span' );
	name.className = 'slice-name';
	name.textContent = label;
	const count = document.createElement( 'span' );
	count.className = 'count';
	count.textContent = `${ shown }/${ members.length }`;
	li.appendChild( eye );
	li.appendChild( name );
	li.appendChild( count );
	if( !anyShown )
		li.classList.add( 'hidden-slice' );
	return li;
}

// Hides (or shows) slices in the ACTIVE view: All edits hiddenSlices, a
// custom view edits its own visible list. Returns whether anything changed.
// Never touches a step.
function setNamesHidden( names, hidden )
{
	const p = project();
	if( !p )
		return false;
	const view = activeViewObject();
	let changed = false;
	for( const name of names )
	{
		if( view )
		{
			const idx = view.slices.indexOf( name );
			if( hidden && idx >= 0 )
			{
				view.slices.splice( idx, 1 );
				changed = true;
			}
			else if( !hidden && idx < 0 )
			{
				view.slices.push( name );
				changed = true;
			}
			continue;
		}
		const idx = p.hiddenSlices.indexOf( name );
		if( hidden && idx < 0 )
		{
			p.hiddenSlices.push( name );
			changed = true;
		}
		else if( !hidden && idx >= 0 )
		{
			p.hiddenSlices.splice( idx, 1 );
			changed = true;
		}
	}
	return changed;
}

function afterVisibilityEdit()
{
	renderSliceList();
	renderSequenceList();
	renderStepBar();
	render();
	scheduleSave();
}

function setSliceHidden( sliceName, hidden )
{
	if( setNamesHidden( [ sliceName ], hidden ) )
		afterVisibilityEdit();
}

document.getElementById( 'showAllBtn' ).addEventListener( 'click', () => {
	if( setNamesHidden( projectSlices().map( s => s.sliceName ), false ) )
		afterVisibilityEdit();
} );

document.getElementById( 'hideAllBtn' ).addEventListener( 'click', () => {
	if( setNamesHidden( projectSlices().map( s => s.sliceName ), true ) )
		afterVisibilityEdit();
} );

// ---------------------------------------------------------------------------
// Sequence list (sidebar, same shape as the slice list)
// ---------------------------------------------------------------------------

function uniqueSequenceName( base )
{
	// Never overwrite an existing sequence, and never collide with a
	// generated pattern name either -- two identical names in Resolume's
	// Sequence dropdown would be indistinguishable.
	const taken = new Set( projectSequences().map( s => s.name ) );
	const isFree = n => !taken.has( n ) && !PRESET_NAMES.has( n );
	if( isFree( base ) )
		return base;
	for( let i = 2; ; ++i )
	{
		const candidate = `${ base } ${ i }`;
		if( isFree( candidate ) )
			return candidate;
	}
}

function selectSequence( index )
{
	// A preview left running would carry on stepping through a sequence you
	// are no longer looking at the start of.
	stopPlay();
	state.currentSequenceIndex = index;
	state.currentStep = 0;
	renderSequenceList();
	renderStepBar();
	render();
}

function renderSequenceList()
{
	const list = document.getElementById( 'sequenceList' );
	list.innerHTML = '';

	const sequences = projectSequences();
	if( sequences.length === 0 )
	{
		const li = document.createElement( 'li' );
		li.className = 'empty-row';
		li.textContent = 'No sequences yet. New makes an empty one to click slices into; ⋯ offers the Factory and Import.';
		list.appendChild( li );
	}

	sequences.forEach( ( seq, i ) => {
		const li = document.createElement( 'li' );
		li.className = 'sequence-row' + ( i === state.currentSequenceIndex ? ' current' : '' );
		if( i === state.currentSequenceIndex )
			li.setAttribute( 'aria-current', 'true' );

		// The direction-sign arrow marks the sequence being edited.
		const marker = document.createElement( 'span' );
		marker.className = 'seq-marker-wrap';
		marker.innerHTML = iconHtml( 'chevron', 'seq-marker' );

		const name = document.createElement( 'span' );
		name.className = 'sequence-name';
		name.textContent = seq.name;
		name.title = 'Click to edit, double-click to rename';

		// Slices this sequence lights that the active view does not show.
		// Those steps light nothing here (and nothing in a plugin on this
		// view) -- said on the row, never edited away.
		const outside = namesOutsideView( [].concat( ...seq.steps ) );
		let outsideStamp = null;
		if( outside.length > 0 )
		{
			// Pictogram + count, not words: the row is narrow and the name
			// must keep the room. The full sentence is the tooltip and the
			// accessible name, and the readout says it again per step.
			outsideStamp = document.createElement( 'span' );
			outsideStamp.className = 'stamp seq-outside';
			outsideStamp.innerHTML = `${ iconHtml( 'eye-off' ) }${ outside.length }`;
			outsideStamp.title = `Lights ${ outside.length } slice${ outside.length === 1 ? '' : 's' } ${ state.activeView ? `outside the view "${ state.activeView }"` : 'hidden in All' }: ${ outside.join( ', ' ) }`;
			outsideStamp.setAttribute( 'aria-label', `${ outside.length } ${ outsideViewWord() }` );
		}

		const count = document.createElement( 'span' );
		count.className = 'step-count';
		const filled = seq.steps.filter( s => s.length > 0 ).length;
		count.innerHTML = `${ filled }/${ seq.steps.length }<span class="unit"> steps</span>`;
		count.title = `${ filled } filled of ${ seq.steps.length } steps`;

		const del = document.createElement( 'button' );
		del.className = 'row-del';
		del.innerHTML = iconHtml( 'x' );
		del.title = 'Delete this sequence';
		del.setAttribute( 'aria-label', `Delete sequence ${ seq.name }` );
		del.addEventListener( 'click', ( ev ) => {
			ev.stopPropagation();
			deleteSequence( i );
		} );

		// Order is the plugins' Sequence dropdown order, so it is worth a
		// control of its own rather than "delete and recreate".
		const actions = document.createElement( 'span' );
		actions.className = 'row-actions';
		const rowButton = ( cls, iconName, title, fn, disabled ) => {
			const b = document.createElement( 'button' );
			b.className = cls;
			b.innerHTML = iconHtml( iconName );
			b.title = title;
			b.setAttribute( 'aria-label', `${ title.replace( / \(.*\)$/, '' ) }: ${ seq.name }` );
			b.disabled = !!disabled;
			b.addEventListener( 'click', ( ev ) => {
				ev.stopPropagation();
				fn();
			} );
			actions.appendChild( b );
		};
		rowButton( 'row-up', 'up', 'Move up (earlier in Resolume\'s Sequence list)', () => moveSequence( i, -1 ), i === 0 );
		rowButton( 'row-down', 'down', 'Move down (later in Resolume\'s Sequence list)', () => moveSequence( i, +1 ), i === sequences.length - 1 );
		rowButton( 'row-dup', 'copy', 'Duplicate this sequence', () => duplicateSequence( i ) );

		// Delete sits with the other row actions so it shares their hover/
		// focus reveal, last, where a reaching click is least likely to land.
		actions.appendChild( del );
		li.appendChild( marker );
		li.appendChild( name );
		if( outsideStamp )
			li.appendChild( outsideStamp );
		li.appendChild( count );
		li.appendChild( actions );
		li.addEventListener( 'click', () => selectSequence( i ) );
		li.addEventListener( 'dblclick', () => renameSequence( i ) );
		list.appendChild( li );
		// The list is short on a small window; keep the one being edited in it.
		// (By hand, not scrollIntoView(): that would scroll the body too.)
		if( i === state.currentSequenceIndex && list.clientHeight > 0 )
		{
			const top = li.offsetTop - list.offsetTop;
			if( top < list.scrollTop )
				list.scrollTop = top;
			else if( top + li.offsetHeight > list.scrollTop + list.clientHeight )
				list.scrollTop = top + li.offsetHeight - list.clientHeight;
		}
	} );

	document.getElementById( 'generatedNote' ).textContent =
		`${ PRESETS.map( p => p.name ).join( ', ' ) }: ${ PRESETS.length } patterns kept up to date automatically from the slices visible in All. They appear only in the plugins' Pattern list, never here — and as presets in the Factory.`;
	// The Factory panel names the same sequences; it follows every change.
	renderFactoryPanel();
}

// Same remap the Refresh offers, on demand. Two uses: you cancelled the
// question at Refresh time and changed your mind, and -- more importantly --
// sequences authored before positions were recorded, which this adopts into
// the system without touching their steps.
document.getElementById( 'remapBtn' ).addEventListener( 'click', async () => {
	const p = project();
	if( !p || p.sequences.length === 0 )
		return;
	const withoutAnchors = p.sequences.filter( s => !Array.isArray( s.anchors ) ).length;
	if( !await uiConfirm(
		`Recalculate the ${ p.sequences.length } sequence(s) in "${ p.name }" against the slice positions as they are now?` +
		( withoutAnchors > 0
			? `\n\n${ withoutAnchors } of them have no recorded positions yet — those keep their steps and simply start following the layout from now on.`
			: '' )
	) )
		return;
	if( project() !== p )
		return;// the document changed under the question (an undo, say)

	const changed = remapSequencesToLayout();
	render();
	renderSequenceList();
	renderStepBar();
	saveState();
	uiAlert( changed > 0
		? `${ changed } sequence(s) recalculated.`
		: 'Nothing changed — every step already lands on the slice nearest its recorded position.' );
} );

// Nova sekvenca brez okna za ime (kot v Hybrid Chaserju); ime se spremeni z
// dvoklikom. Dolga je kot trenutna, sicer 16 korakov: Step v pluginih pokrije
// en cel prehod, zato bi sekvence razlicnih dolzin ob preklopu skocile v tempu.
function newEmptySequence()
{
	const p = project();
	if( !p )
		return;
	const current = currentSequence();
	const length = current ? Math.max( 1, current.steps.length ) : 16;
	const steps = Array.from( { length }, () => [] );
	p.sequences.push( { name: uniqueSequenceName( `Sequence ${ p.sequences.length + 1 }` ), steps, anchors: steps.map( () => [] ) } );
	selectSequence( p.sequences.length - 1 );
	scheduleSave();
}

document.getElementById( 'newSequenceBtn' ).addEventListener( 'click', () => newEmptySequence() );
document.getElementById( 'newEmptySequenceBtn' ).addEventListener( 'click', () => newEmptySequence() );
document.getElementById( 'newFactorySequenceBtn' ).addEventListener( 'click', () => {
	setMode( 'factory' );
	newFactorySequence();
} );
document.getElementById( 'duplicateSequenceBtn' ).addEventListener( 'click', () => {
	if( currentSequence() )
		duplicateSequence( state.currentSequenceIndex );
} );

async function renameSequence( index )
{
	const p = project();
	const seq = p && p.sequences[ index ];
	if( !seq )
		return;
	const name = await uiPrompt( 'Rename sequence:', seq.name );
	if( !name || name.trim() === seq.name || project() !== p || p.sequences[ index ] !== seq )
		return;
	// Take the name out of the taken-set first, so renaming "Foo" to "Foo"
	// with different capitalisation doesn't turn into "Foo 2".
	const original = seq.name;
	seq.name = '';
	seq.name = uniqueSequenceName( name.trim() ) || original;
	renderSequenceList();
	scheduleSave();
}

async function deleteSequence( index )
{
	const p = project();
	const seq = p && p.sequences[ index ];
	if( !seq )
		return;
	if( !await uiConfirm( `Delete sequence "${ seq.name }"?\n\n⌘Z brings it back.`, { okLabel: 'Delete' } ) )
		return;
	if( project() !== p || p.sequences[ index ] !== seq )
		return;
	stopPlay();
	p.sequences.splice( index, 1 );
	state.currentSequenceIndex = Math.max( 0, Math.min( state.currentSequenceIndex, p.sequences.length - 1 ) );
	state.currentStep = 0;
	renderSequenceList();
	renderStepBar();
	render();
	scheduleSave();
}

// Anchors are copied as they are rather than recaptured: the copy has
// identical steps, and an original whose anchors still describe an older
// layout (a remap declined at Refresh) should hand that on, not lose it.
function duplicateSequence( index )
{
	const p = project();
	const seq = p && p.sequences[ index ];
	if( !seq )
		return;
	stopPlay();
	const copy = {
		name: uniqueSequenceName( `${ seq.name } copy` ),
		steps: seq.steps.map( step => step.slice() ),
	};
	if( Array.isArray( seq.anchors ) )
		copy.anchors = JSON.parse( JSON.stringify( seq.anchors ) );
	p.sequences.splice( index + 1, 0, copy );
	selectSequence( index + 1 );
	scheduleSave();
}

function moveSequence( index, delta )
{
	const p = project();
	const to = index + delta;
	if( !p || to < 0 || to >= p.sequences.length )
		return;
	const [ seq ] = p.sequences.splice( index, 1 );
	p.sequences.splice( to, 0, seq );
	// Keep the same SEQUENCE selected, wherever it now sits.
	if( state.currentSequenceIndex === index )
		state.currentSequenceIndex = to;
	else if( state.currentSequenceIndex === to )
		state.currentSequenceIndex = index;
	renderSequenceList();
	scheduleSave();
}

// ---------------------------------------------------------------------------
// Projects
// ---------------------------------------------------------------------------

function uniqueProjectName( base )
{
	const taken = new Set( state.projects.map( p => p.name ) );
	if( !taken.has( base ) )
		return base;
	for( let i = 2; ; ++i )
	{
		const candidate = `${ base } ${ i }`;
		if( !taken.has( candidate ) )
			return candidate;
	}
}

function renderProjectSelect()
{
	const select = document.getElementById( 'projectSelect' );
	select.innerHTML = '';
	state.projects.forEach( ( p, i ) => {
		const opt = document.createElement( 'option' );
		opt.value = String( i );
		opt.textContent = p.name;
		select.appendChild( opt );
	} );
	select.value = String( state.activeIndex );
	renderCaptureInfo();
	renderPluginMode();// the status line names the wall
}

function renderCaptureInfo()
{
	const p = project();
	const info = document.getElementById( 'captureInfo' );
	if( !p )
	{
		info.textContent = '';
		return;
	}
	const when = p.capturedAt ? new Date( p.capturedAt ) : null;
	const stamp = when && !isNaN( when ) ? when.toLocaleTimeString() : 'never';
	info.textContent = `${ p.slices.length } slices · pulled ${ stamp }`;

	// The dot only says "the source file changed since this project's last
	// pull" -- it can't know whether that's a new slice or an unrelated
	// tweak, so it nudges rather than acts.
	const stale = state.liveMtime > 0 && p.capturedMtime !== undefined && state.liveMtime > ( p.capturedMtime || 0 );
	document.getElementById( 'refreshDot' ).classList.toggle( 'stale', !!stale );
}

document.getElementById( 'projectSelect' ).addEventListener( 'change', async ( ev ) => {
	// Flush anything pending against the OLD project before switching, or
	// the debounce would write it into the new one's slot.
	await saveState();
	stopPlay();
	state.activeIndex = parseInt( ev.target.value, 10 );
	state.currentSequenceIndex = 0;
	state.currentStep = 0;
	state.selection = [];
	resetViewsForProject();// pogledi pripadajo steni
	renderProjectSelect();
	renderSourceSelect();
	renderViewControls();
	renderSequenceList();
	renderSliceList();
	renderStepBar();
	renderPixelmapToolbar();
	renderExportInfo();
	renderInspector();
	renderDirectionsPanel();
	resetAllViews();// a different wall opens at fit
	computeTransform();
	render();
	// See "Undo / redo": an undo must never switch project behind your back.
	resetUndoHistory();
	// In Live, switching project rewrites the plugins' file, so Resolume
	// follows. In Hold it only records which project is open.
	await saveState();
	// Projects can sit on different sources, so the staleness dot has to be
	// re-evaluated against the new one rather than carried over.
	pollLiveMtime();
} );

document.getElementById( 'newProjectBtn' ).addEventListener( 'click', async () => {
	const name = await uiPrompt( 'New project name:', `Project ${ state.projects.length + 1 }` );
	if( !name )
		return;
	await saveState();
	await fetchSources();

	// Name the project after a saved screen setup and it binds to that setup
	// straight away -- which is the point of naming them the same. Otherwise
	// it starts on the live output, and you can repoint it with the "Slices
	// from" dropdown at any time.
	const wanted = name.trim();
	const match = state.sources.find( s => s.id && s.name.toLowerCase() === wanted.toLowerCase() );
	const sourceId = match ? match.id : '';

	const pulled = await fetchSourceSlices( sourceId );
	const p = newProject( uniqueProjectName( wanted ), pulled.slices );
	p.source = sourceId;
	p.capturedMtime = pulled.mtime;
	p.compWidth = pulled.compWidth;
	p.compHeight = pulled.compHeight;
	stopPlay();
	state.projects.push( p );
	state.activeIndex = state.projects.length - 1;
	state.currentSequenceIndex = 0;
	state.currentStep = 0;
	state.selection = [];
	resetViewsForProject();
	state.liveMtime = pulled.mtime;
	renderProjectSelect();
	renderSourceSelect();
	renderViewControls();
	renderSequenceList();
	renderSliceList();
	renderStepBar();
	renderPixelmapToolbar();
	renderExportInfo();
	renderInspector();
	renderDirectionsPanel();
	resetAllViews();// a different wall opens at fit
	computeTransform();
	render();
	await saveState();
} );

document.getElementById( 'renameProjectBtn' ).addEventListener( 'click', async () => {
	const p = project();
	if( !p )
		return;
	const name = await uiPrompt( 'Rename project:', p.name );
	if( !name || project() !== p )
		return;
	const original = p.name;
	p.name = '';
	p.name = uniqueProjectName( name.trim() ) || original;
	renderProjectSelect();
	scheduleSave();
} );

document.getElementById( 'deleteProjectBtn' ).addEventListener( 'click', async () => {
	const p = project();
	if( !p )
		return;
	if( state.projects.length <= 1 )
	{
		uiAlert( 'At least one project must remain.' );
		return;
	}
	if( !await uiConfirm( `Delete project "${ p.name }" and all ${ p.sequences.length } of its sequences?`, { okLabel: 'Delete' } ) )
		return;
	if( project() !== p )
		return;
	stopPlay();
	state.projects.splice( state.activeIndex, 1 );
	state.activeIndex = Math.max( 0, state.activeIndex - 1 );
	state.currentSequenceIndex = 0;
	state.currentStep = 0;
	state.selection = [];
	resetViewsForProject();// pogledi pripadajo steni
	renderProjectSelect();
	renderSourceSelect();
	renderViewControls();
	renderSequenceList();
	renderSliceList();
	renderStepBar();
	renderPixelmapToolbar();
	renderExportInfo();
	renderInspector();
	renderDirectionsPanel();
	resetAllViews();// a different wall opens at fit
	computeTransform();
	render();
	scheduleSave();
	pollLiveMtime();
} );

// ---------------------------------------------------------------------------
// Refresh -- pull the live Advanced Output into THIS project
// ---------------------------------------------------------------------------

function renderSourceSelect()
{
	const select = document.getElementById( 'sourceSelect' );
	const p = project();
	const current = p ? ( p.source || '' ) : '';
	select.innerHTML = '';

	const ids = state.sources.map( s => s.id );
	const options = state.sources.slice();
	// Keep a project pointing at a preset that has since vanished, and say
	// so, rather than silently snapping it back to the live output.
	if( current && !ids.includes( current ) )
		options.push( { id: current, name: sourceName( current ) } );

	for( const s of options )
	{
		const opt = document.createElement( 'option' );
		opt.value = s.id;
		opt.textContent = s.name;
		select.appendChild( opt );
	}
	select.value = current;
}

// Shared by the Refresh button and by switching source: both mean "replace
// this project's layout with what that file says right now".
async function pullFromSource( sourceId )
{
	const p = project();
	if( !p )
		return;

	const pulled = await fetchSourceSlices( sourceId );
	state.liveMtime = pulled.mtime;

	if( pulled.slices.length === 0 )
	{
		uiAlert( `"${ sourceName( sourceId ) }" has no slices right now, or the file could not be read.\n\nNothing was changed.` );
		renderSourceSelect();// put the dropdown back on the project's real source
		return;
	}

	const oldNames = p.slices.map( s => s.sliceName );
	const newNames = pulled.slices.map( s => s.sliceName );
	const kept = newNames.filter( n => oldNames.includes( n ) );

	// Zero overlap almost always means this is a *different* wall -- either
	// Arena has another project loaded, or the wrong preset got picked --
	// and pulling would quietly swap this project's whole layout out from
	// under its sequences. Worth one question.
	if( oldNames.length > 0 && kept.length === 0 )
	{
		const ok = await uiConfirm(
			`"${ sourceName( sourceId ) }" shares no slice names with project "${ p.name }" ` +
			`(${ oldNames.length } here, ${ newNames.length } there).\n\n` +
			'That usually means it is a different wall. Replace this project\'s layout anyway?'
		);
		if( !ok || project() !== p )
		{
			renderSourceSelect();
			return;
		}
	}

	const added = newNames.filter( n => !oldNames.includes( n ) );
	const removed = oldNames.filter( n => !newNames.includes( n ) );

	const oldSlices = p.slices;
	const moved    = layoutPositionsMoved( oldSlices, pulled.slices );

	p.source = sourceId || '';
	p.slices = pulled.slices;
	p.compWidth = pulled.compWidth;
	p.compHeight = pulled.compHeight;
	p.capturedAt = new Date().toISOString();
	p.capturedMtime = pulled.mtime;

	// Pixelmap overrides for slices that just disappeared are LEFT ALONE, the
	// same rule Refresh already follows for hidden names: a slice that comes
	// back keeps its settings, and a stale entry is simply never looked up.
	// Only the selection is pruned, because it drives what the inspector edits
	// right now.
	const liveNames = new Set( pulled.slices.map( s => s.sliceName ) );
	state.selection = state.selection.filter( n => liveNames.has( n ) );

	// Hidden names are left exactly as they are, even when they refer to
	// slices that just disappeared: a slice that comes back keeps its hidden
	// state. The plugins ignore names they can't find, so stale entries cost
	// nothing.

	// Slices moved, so every hand-built sequence is now drawing its movement
	// over a wall that no longer looks like the one it was authored on. Offer
	// to re-resolve it from the recorded positions -- this is the whole point
	// of anchors, and skipping it is what made the plugin look like it was
	// still playing the old layout.
	let remapped = 0;
	if( moved && p.sequences.length > 0 )
	{
		const ok = await uiConfirm(
			'Slice positions changed.\n\n' +
			`Recalculate the ${ p.sequences.length } sequence(s) in "${ p.name }" so each step keeps ` +
			'the same place on the wall?\n\n' +
			'Cancel keeps the exact slice names each step already has.'
		);
		if( ok )
			remapped = remapSequencesToLayout();
	}

	renderSourceSelect();
	renderProjectSelect();
	renderViewControls();
	renderSliceList();
	renderSequenceList();
	renderStepBar();
	renderPixelmapToolbar();
	renderInspector();
	renderDirectionsPanel();
	resetAllViews();// the layout may have moved; open it at fit
	computeTransform();
	render();
	await saveState();

	const info = document.getElementById( 'captureInfo' );
	const parts = [];
	if( added.length > 0 || removed.length > 0 )
		parts.push( `+${ added.length } new, −${ removed.length } gone` );
	if( remapped > 0 )
		parts.push( `${ remapped } sequence(s) recalculated` );
	else if( moved )
		parts.push( 'positions moved' );
	info.textContent = parts.length > 0 ? parts.join( ' · ' ) : 'No change — same slices';
	info.classList.add( 'flash' );
	setTimeout( () => {
		info.classList.remove( 'flash' );
		renderCaptureInfo();
	}, 2600 );
}

document.getElementById( 'refreshBtn' ).addEventListener( 'click', async () => {
	// Re-list first: a screen setup you just saved in Arena should show up
	// in the dropdown without reloading the page.
	await fetchSources();
	renderSourceSelect();
	const p = project();
	await pullFromSource( p ? p.source : '' );
} );

document.getElementById( 'sourceSelect' ).addEventListener( 'change', async ( ev ) => {
	await pullFromSource( ev.target.value );
} );

// Cheap poll so the Refresh dot lights up on its own when the project's
// source file changes. Only reads an mtime; it never touches the project or
// the files.
async function pollLiveMtime()
{
	const p = project();
	try
	{
		const res = await fetch( '/api/ping?source=' + encodeURIComponent( p ? p.source || '' : '' ) );
		const data = await res.json();
		state.liveMtime = data.screensetupMtime || state.liveMtime;
		renderCaptureInfo();
		// The server answered, so a save that failed earlier (server
		// restarted, app relaunched) can land now without waiting for the
		// next edit. saveState() keeps its own guard.
		if( saveFailed )
			saveState();
	}
	catch ( e )
	{
		// Server restarted or went away -- nothing to do, try again later.
	}
}

// ---------------------------------------------------------------------------
// Step bar
// ---------------------------------------------------------------------------

// Index of the last step that has anything in it, +1. Everything before that
// is treated as the user's hand-made source block.
function filledStepCount( seq )
{
	let last = -1;
	seq.steps.forEach( ( step, i ) => {
		if( step.length > 0 )
			last = i;
	} );
	return last + 1;
}

document.getElementById( 'fillBtn' ).addEventListener( 'click', () => {
	const seq = currentSequence();
	if( !seq )
		return;
	const n = filledStepCount( seq );
	if( n === 0 )
		return;
	seq.steps = repeatSteps( seq.steps.slice( 0, n ), seq.steps.length, false );
	captureAnchors( seq );
	render();
	renderStepBar();
	renderSequenceList();
	scheduleSave();
} );

document.getElementById( 'fillPingPongBtn' ).addEventListener( 'click', () => {
	const seq = currentSequence();
	if( !seq )
		return;
	const n = filledStepCount( seq );
	if( n === 0 )
		return;
	seq.steps = repeatSteps( seq.steps.slice( 0, n ), seq.steps.length, true );
	captureAnchors( seq );
	render();
	renderStepBar();
	renderSequenceList();
	scheduleSave();
} );

document.getElementById( 'clearStepsBtn' ).addEventListener( 'click', async () => {
	const seq = currentSequence();
	if( !seq )
		return;
	// The only deliberately destructive control here, so it asks first --
	// still, even with undo: it empties a whole sequence on the live wall.
	if( !await uiConfirm( `Clear all steps of "${ seq.name }"?`, { okLabel: 'Clear' } ) || currentSequence() !== seq )
		return;
	seq.steps = seq.steps.map( () => [] );
	captureAnchors( seq );
	render();
	renderStepBar();
	renderSequenceList();
	scheduleSave();
} );

// Trenutna sekvenca v spodnjem traku, v vseh nacinih s trakom.
function renderSeqNav()
{
	const nameEl = document.getElementById( 'seqNavName' );
	if( !nameEl )
		return;
	const seqs = projectSequences();
	const seq = currentSequence();
	nameEl.textContent = seq ? seq.name : 'No sequence';
	nameEl.title = seq ? `Sequence ${ state.currentSequenceIndex + 1 } of ${ seqs.length }: ${ seq.name } (double-click to rename)` : 'No sequences yet';
	document.getElementById( 'prevSequenceBtn' ).disabled = seqs.length < 2;
	document.getElementById( 'nextSequenceBtn' ).disabled = seqs.length < 2;
}

function stepSequence( delta )
{
	const n = projectSequences().length;
	if( n < 2 )
		return;
	selectSequence( ( state.currentSequenceIndex + delta + n ) % n );
	if( state.mode === 'factory' )
		renderFactoryPanel();
}

document.getElementById( 'prevSequenceBtn' ).addEventListener( 'click', () => stepSequence( -1 ) );
document.getElementById( 'nextSequenceBtn' ).addEventListener( 'click', () => stepSequence( +1 ) );
document.getElementById( 'seqNavName' ).addEventListener( 'dblclick', () => {
	if( currentSequence() )
		renameSequence( state.currentSequenceIndex );
} );

// En stavek na vrhu platna, ki pove, kaj zdaj klikneš. Ne prestreze klika.
function renderStageHint()
{
	const el = document.getElementById( 'stageHint' );
	if( !el )
		return;
	let text = '';
	const onWall = state.mode === 'sequences' || state.mode === 'views' || state.mode === 'factory';
	if( onWall && projectSlices().length === 0 )
		text = 'This project has no slices yet: choose where they come from in "Slices from" and press Refresh.';
	else if( state.mode === 'sequences' )
	{
		const seq = currentSequence();
		if( !seq )
			text = 'No sequence yet: press New in the Sequences panel.';
		else if( visibleSlices().length === 0 )
			text = `The view "${ state.activeView || 'All' }" shows no slices: pick another view in the corner, or add slices to it on the Views page.`;
		else if( !state.playing && ( seq.steps[ state.currentStep ] || [] ).length === 0 )
			text = `Step ${ state.currentStep + 1 } is empty: click or drag across slices to light them${ autoAdvanceEnabled() ? ', then it moves on to the next step' : ', then pick the next step below' }.`;
	}
	else if( state.mode === 'views' )
		text = state.activeView
			? `Editing the view "${ state.activeView }": click slices (or drag a box) to add or remove them.`
			: 'Editing All: click a slice (or drag a box) to hide it from every plugin; click again to bring it back.';
	el.textContent = text;
	el.hidden = !text;
}

function renderStepBar()
{
	renderSeqNav();
	const seq = currentSequence();
	const container = document.getElementById( 'stepButtons' );
	container.innerHTML = '';
	// "Where am I" in numbers, next to the step tools.
	const position = document.getElementById( 'stepPosition' );
	position.innerHTML = seq && seq.steps.length > 0
		? `<span class="sp-word">Step </span>${ Math.min( state.currentStep, seq.steps.length - 1 ) + 1 } / ${ seq.steps.length }`
		: 'Step';
	// The count field follows the sequence, except while you are typing in it.
	const countField = document.getElementById( 'stepCountInput' );
	countField.disabled = !seq;
	if( document.activeElement !== countField )
		countField.value = seq ? String( seq.steps.length ) : '';
	if( !seq )
		return;
	// The fill bar is the share of the visible wall this step lights. A step
	// that lights anything gets at least a sliver, so "something" never reads
	// as "nothing" on a big wall.
	const visibleNames = new Set( visibleSlices().map( s => s.sliceName ) );
	const wall = Math.max( 1, visibleNames.size );
	// Steps an instance in Resolume is playing right now (monitor.js).
	const liveSteps = monitorLiveSteps( seq );
	let currentBtn = null;
	seq.steps.forEach( ( step, i ) => {
		const lit = step.filter( name => visibleNames.has( name ) ).length;
		const btn = document.createElement( 'button' );
		// Every 4th step from 1 (1, 5, 9 …) is a downbeat: a tick above it and
		// a wider gap before it, so a long sequence reads in bars of four.
		// Shape and spacing, not colour -- the colours here are all taken.
		btn.className = 'step-btn' + ( i === state.currentStep ? ' current' : '' ) + ( step.length === 0 ? ' empty' : '' ) + ( i % 4 === 0 ? ' downbeat' : '' );
		btn.dataset.step = String( i );
		const pct = lit === 0 ? 0 : Math.max( 12, Math.round( lit / wall * 100 ) );
		// A bar under the cell, in ink, when Resolume plays this step right
		// now (monitor.js): where the show is, not a state of the step.
		const live = liveSteps.has( i );
		btn.innerHTML = `<span>${ i + 1 }</span><span class="step-fill"><span style="width:${ pct }%"></span></span>${ live ? '<span class="playhead-mark" aria-hidden="true"></span>' : '' }`;
		btn.title = `Step ${ i + 1 } — ${ step.length } slice(s). Drag onto another step to copy it there.${ live ? ' Resolume is playing this step now.' : '' }`;
		btn.setAttribute( 'aria-label', `Step ${ i + 1}, ${ step.length === 0 ? 'empty' : step.length + ' slice' + ( step.length === 1 ? '' : 's' ) }` );
		if( i === state.currentStep )
		{
			btn.setAttribute( 'aria-current', 'step' );
			currentBtn = btn;
		}
		btn.addEventListener( 'click', () => {
			if( swallowStepClick )
				return;// the end of a drag, not a click
			state.currentStep = i;
			renderStepBar();
			render();
		} );
		container.appendChild( btn );
	} );
	// Only the strip scrolls, so keep the current step inside it -- the arrow
	// keys and Play move it past the visible edge on a long sequence.
	// Centred, because the strip's far edge fades out and the current step
	// must never sit under the fade. Set on the strip itself rather than with
	// scrollIntoView(), which also scrolls every ancestor -- including the
	// overflow:hidden body, which then stays shifted with no scrollbar.
	const scroller = document.getElementById( 'stepScroller' );
	if( currentBtn && scroller && scroller.clientWidth > 0 )
	{
		const want = currentBtn.offsetLeft - container.offsetLeft - ( scroller.clientWidth - currentBtn.offsetWidth ) / 2;
		const left = Math.max( 0, want );
		if( Math.abs( scroller.scrollLeft - left ) > 1 && !( stepDrag && stepDrag.active ) )
			scroller.scrollLeft = left;
	}
	if( stepDrag && stepDrag.active )
		paintStepDrag();// the cells were just rebuilt; put the drag marks back
}

// ---------------------------------------------------------------------------
// Step operations. Every one ends in captureAnchors(): they all mutate
// seq.steps, and a mutation without it silently stops that sequence following
// the layout (see "Position anchors" in Chaser/CLAUDE.md).
// ---------------------------------------------------------------------------

function afterStepEdit( seq )
{
	captureAnchors( seq );
	renderStepBar();
	render();
	renderSequenceList();
	scheduleSave();
}

function insertStepAfter()
{
	const seq = currentSequence();
	if( !seq )
		return;
	const at = Math.min( state.currentStep + 1, seq.steps.length );
	seq.steps.splice( at, 0, [] );
	state.currentStep = at;
	afterStepEdit( seq );
}

function appendStep()
{
	const seq = currentSequence();
	if( !seq )
		return;
	seq.steps.push( [] );
	state.currentStep = seq.steps.length - 1;
	afterStepEdit( seq );
}

function duplicateStep()
{
	const seq = currentSequence();
	if( !seq )
		return;
	ensureStepArray( seq, state.currentStep );
	seq.steps.splice( state.currentStep + 1, 0, seq.steps[ state.currentStep ].slice() );
	state.currentStep += 1;
	afterStepEdit( seq );
}

function moveStep( delta )
{
	const seq = currentSequence();
	const to = state.currentStep + delta;
	if( !seq || to < 0 || to >= seq.steps.length )
		return;
	const [ step ] = seq.steps.splice( state.currentStep, 1 );
	seq.steps.splice( to, 0, step );
	state.currentStep = to;
	afterStepEdit( seq );
}

// No confirmation: ⌘Z undoes it. A sequence keeps at least one step, so
// deleting the last one empties it instead of leaving nothing to click into.
function deleteStep()
{
	const seq = currentSequence();
	if( !seq )
		return;
	if( seq.steps.length <= 1 )
	{
		if( seq.steps.length === 1 && seq.steps[ 0 ].length > 0 )
		{
			seq.steps[ 0 ] = [];
			afterStepEdit( seq );
		}
		return;
	}
	seq.steps.splice( state.currentStep, 1 );
	state.currentStep = Math.min( state.currentStep, seq.steps.length - 1 );
	afterStepEdit( seq );
}

document.getElementById( 'addStepBtn' ).addEventListener( 'click', appendStep );
document.getElementById( 'removeStepBtn' ).addEventListener( 'click', deleteStep );
document.getElementById( 'insertStepBtn' ).addEventListener( 'click', insertStepAfter );
document.getElementById( 'duplicateStepBtn' ).addEventListener( 'click', duplicateStep );
document.getElementById( 'moveStepLeftBtn' ).addEventListener( 'click', () => moveStep( -1 ) );
document.getElementById( 'moveStepRightBtn' ).addEventListener( 'click', () => moveStep( +1 ) );

// ⌥←: the mirror of ⌥→ / Add. Never below one step, same as Delete; no
// question, because ⌘Z brings it back.
function removeLastStep()
{
	const seq = currentSequence();
	if( !seq || seq.steps.length <= 1 )
		return false;
	seq.steps.pop();
	state.currentStep = Math.min( state.currentStep, seq.steps.length - 1 );
	afterStepEdit( seq );
	return true;
}

// The step-count field. Growing appends empty steps; shrinking only asks when
// a step it would drop actually lights something -- trimming empty tail steps
// is housekeeping, not a loss. One undo step either way.
const kMaxSteps = 1024;

async function setStepCount( wanted )
{
	const seq = currentSequence();
	if( !seq )
		return false;
	// Written directly, not via renderStepBar(): that one leaves a focused
	// field alone, and after a Cancel the dialog hands focus straight back
	// to it -- which left "12" in the box over a sequence still 20 long.
	const showRealCount = () => {
		const now = currentSequence();
		document.getElementById( 'stepCountInput' ).value = now ? String( now.steps.length ) : '';
		renderStepBar();
	};
	const n = Math.max( 1, Math.min( kMaxSteps, Math.round( Number( wanted ) ) || seq.steps.length ) );
	if( n === seq.steps.length )
	{
		showRealCount();// put a clamped or junk entry back to the real count
		return false;
	}
	if( n > seq.steps.length )
	{
		while( seq.steps.length < n )
			seq.steps.push( [] );
		afterStepEdit( seq );
		showRealCount();
		return true;
	}
	const dropped = seq.steps.length - n;
	const lit = seq.steps.slice( n ).filter( step => step.length > 0 ).length;
	if( lit > 0 )
	{
		const ok = await uiConfirm(
			`Shorten "${ seq.name }" to ${ n } step${ n === 1 ? '' : 's' }?\n\n` +
			`That deletes the last ${ dropped } step${ dropped === 1 ? '' : 's' }, ${ lit } of which light slices. ⌘Z brings them back.`,
			{ okLabel: `Delete ${ dropped } step${ dropped === 1 ? '' : 's' }` }
		);
		// The question is asynchronous: an undo or a sequence switch while it
		// was open means the answer is about something that is gone.
		if( !ok || currentSequence() !== seq || seq.steps.length <= n )
		{
			showRealCount();
			return false;
		}
	}
	seq.steps.length = n;
	state.currentStep = Math.min( state.currentStep, n - 1 );
	afterStepEdit( seq );
	showRealCount();
	return true;
}

{
	const field = document.getElementById( 'stepCountInput' );
	// `change` only: it fires on Enter and on leaving the field, so the arrow
	// keys can walk the number without adding and dropping steps on the way.
	field.addEventListener( 'change', () => setStepCount( field.value ) );
	field.addEventListener( 'keydown', ( ev ) => {
		if( ev.key === 'Escape' )
		{
			renderStepBar();
			field.blur();
		}
	} );
}

// Copies one step's slices over each target step (a copy, not a merge: the
// target ends up lighting exactly what the source lights). Returns how many
// steps it wrote. One scheduleSave(), so one undo step however many targets.
function copyStepTo( from, targets, focus )
{
	const seq = currentSequence();
	if( !seq || !Array.isArray( seq.steps[ from ] ) )
		return 0;
	const source = seq.steps[ from ].slice();
	let written = 0;
	for( const t of targets )
	{
		if( t === from || t < 0 || t >= seq.steps.length )
			continue;
		seq.steps[ t ] = source.slice();
		++written;
	}
	if( written === 0 )
		return 0;
	if( typeof focus === 'number' && focus >= 0 && focus < seq.steps.length )
		state.currentStep = focus;
	afterStepEdit( seq );
	return written;
}

// Every n-th step from the target on, n being the distance from source to
// target, until the end of the sequence -- or, dragged to the left, until its
// start. Source 2 dropped on 6 of 16 -> 6, 10, 14.
function multiCopyTargets( from, target, length )
{
	const n = target - from;
	const out = [];
	if( n === 0 )
		return out;
	for( let t = target; t >= 0 && t < length; t += n )
		out.push( t );
	return out;
}

// ---------------------------------------------------------------------------
// Drag a step onto another to copy it
//
// Mouse events, not HTML drag-and-drop: the hold-to-multiply timer and the
// arcs need the pointer continuously, and the window's file-drop handler
// (which must swallow every file drop, see Chaser/CLAUDE.md) stays out of it.
// A press that never moves 5 px is still a click that selects the step.
// ---------------------------------------------------------------------------

const kStepDragThresholdPx = 5;
const kMultiCopyHoldMs = 500;
let stepDrag = null;// { from, x, y, active, target, multi, timer, scrollTimer, clientX, clientY }
let swallowStepClick = false;

document.getElementById( 'stepButtons' ).addEventListener( 'mousedown', ( ev ) => {
	if( ev.button !== 0 || !ev.target || !ev.target.closest )
		return;
	const cell = ev.target.closest( '.step-btn' );
	if( !cell || !currentSequence() )
		return;
	stepDrag = {
		from: Number( cell.dataset.step ),
		x: ev.clientX,
		y: ev.clientY,
		clientX: ev.clientX,
		clientY: ev.clientY,
		active: false,
		target: null,
		multi: false,
		timer: null,
		scrollTimer: null,
	};
} );

function stepCellAt( clientX, clientY )
{
	const el = document.elementFromPoint( clientX, clientY );
	const cell = el && el.closest ? el.closest( '.step-btn' ) : null;
	return cell && cell.dataset.step !== undefined ? Number( cell.dataset.step ) : null;
}

function updateStepDragTarget()
{
	const d = stepDrag;
	if( !d || !d.active )
		return;
	let target = stepCellAt( d.clientX, d.clientY );
	if( target === d.from )
		target = null;
	if( target !== d.target )
	{
		d.target = target;
		d.multi = false;
		clearTimeout( d.timer );
		if( target !== null )
			d.timer = setTimeout( () => {
				if( stepDrag === d && d.target === target )
				{
					d.multi = true;
					paintStepDrag();
				}
			}, kMultiCopyHoldMs );
		paintStepDrag();
	}
}

window.addEventListener( 'mousemove', ( ev ) => {
	const d = stepDrag;
	if( !d )
		return;
	d.clientX = ev.clientX;
	d.clientY = ev.clientY;
	if( !d.active )
	{
		if( Math.hypot( ev.clientX - d.x, ev.clientY - d.y ) < kStepDragThresholdPx )
			return;
		d.active = true;
		document.body.classList.add( 'step-dragging' );
		// A long sequence scrolls; hovering near either end of the strip
		// carries the drag on into the steps it can't see.
		d.scrollTimer = setInterval( () => {
			const scroller = document.getElementById( 'stepScroller' );
			const r = scroller.getBoundingClientRect();
			const edge = 36;
			let dx = 0;
			if( d.clientX < r.left + edge )
				dx = -Math.ceil( ( r.left + edge - d.clientX ) / 3 );
			else if( d.clientX > r.right - edge )
				dx = Math.ceil( ( d.clientX - ( r.right - edge ) ) / 3 );
			if( dx !== 0 && d.clientY > r.top - 40 && d.clientY < r.bottom + 40 )
			{
				scroller.scrollLeft += dx;
				updateStepDragTarget();
				paintStepDrag();
			}
		}, 16 );
	}
	ev.preventDefault();// no text selection while dragging
	updateStepDragTarget();
} );

window.addEventListener( 'mouseup', () => {
	const d = stepDrag;
	if( !d )
		return;
	const seq = currentSequence();
	const commit = d.active && d.target !== null && seq;
	const targets = commit ? ( d.multi ? multiCopyTargets( d.from, d.target, seq.steps.length ) : [ d.target ] ) : [];
	if( targets.length > 0 )
	{
		// The click that follows this mouseup (when it lands on a cell) is
		// the end of the copy, not a request to select that cell. A drag
		// that copied nothing -- a sloppy click let go on its own cell --
		// keeps its click and still selects the step.
		swallowStepClick = true;
		setTimeout( () => {
			swallowStepClick = false;
		}, 0 );
	}
	endStepDrag();
	if( targets.length > 0 )
		copyStepTo( d.from, targets, d.target );
} );

function endStepDrag()
{
	const d = stepDrag;
	if( !d )
		return;
	stepDrag = null;
	clearTimeout( d.timer );
	clearInterval( d.scrollTimer );
	document.body.classList.remove( 'step-dragging' );
	for( const cell of document.querySelectorAll( '.step-btn.copy-source, .step-btn.copy-target' ) )
		cell.classList.remove( 'copy-source', 'copy-target' );
	const arcs = document.getElementById( 'copyArcs' );
	if( arcs )
		arcs.replaceChildren();
	readoutOverride = null;
	render();
}

// Esc cancels a held drag or box, ahead of everything else Esc does (stop
// Play, close a menu) -- capture phase, and swallowed.
window.addEventListener( 'keydown', ( ev ) => {
	if( ev.key !== 'Escape' || isDialogOpen() )
		return;
	if( stepDrag && stepDrag.active )
	{
		ev.preventDefault();
		ev.stopImmediatePropagation();
		swallowStepClick = true;
		setTimeout( () => {
			swallowStepClick = false;
		}, 0 );
		endStepDrag();
	}
	else if( box && box.active )
	{
		ev.preventDefault();
		ev.stopImmediatePropagation();
		endBox( false );
	}
}, true );

// Marks the source and the target(s) and draws the arcs. White (selection):
// until release this is a selection of where the copy will go, not anything
// lit.
function paintStepDrag()
{
	const d = stepDrag;
	const seq = currentSequence();
	if( !d || !d.active || !seq )
		return;
	const targets = d.target === null ? [] : d.multi ? multiCopyTargets( d.from, d.target, seq.steps.length ) : [ d.target ];
	const wanted = new Set( targets );
	for( const cell of document.querySelectorAll( '#stepButtons .step-btn' ) )
	{
		const i = Number( cell.dataset.step );
		cell.classList.toggle( 'copy-source', i === d.from );
		cell.classList.toggle( 'copy-target', wanted.has( i ) );
	}
	drawCopyArcs( d.from, targets );

	const fromN = d.from + 1;
	let text;
	if( targets.length === 0 )
		text = `Copy step <b>${ fromN }</b> — drop it on another step · Esc cancels`;
	else if( !d.multi )
		text = `Copy step <b>${ fromN }</b> onto step <b>${ d.target + 1 }</b> · hold to copy it to every ${ Math.abs( d.target - d.from ) }${ ordinalSuffix( Math.abs( d.target - d.from ) ) } step · Esc cancels`;
	else
	{
		const shown = targets.slice( 0, 6 ).map( t => t + 1 ).join( ', ' ) + ( targets.length > 6 ? ' …' : '' );
		text = `Copy step <b>${ fromN }</b> onto <b>${ targets.length } step${ targets.length === 1 ? '' : 's' }</b>: ${ shown } · Esc cancels`;
	}
	readoutOverride = text;
	renderStageReadout( seq, [] );
}

function ordinalSuffix( n )
{
	if( n % 100 >= 11 && n % 100 <= 13 )
		return 'th';
	return [ 'th', 'st', 'nd', 'rd' ][ n % 10 ] || 'th';
}

// The arcs live in one SVG laid over the transport row and the strip of
// canvas just above it, clipped to the strip's own width so an arc to a step
// scrolled out of sight simply leaves the visible part. Drawn only during a
// drag; nothing is left behind.
function drawCopyArcs( from, targets )
{
	const bar = document.getElementById( 'stepBar' );
	const scroller = document.getElementById( 'stepScroller' );
	let svg = document.getElementById( 'copyArcs' );
	if( !svg )
	{
		svg = document.createElementNS( 'http://www.w3.org/2000/svg', 'svg' );
		svg.id = 'copyArcs';
		svg.setAttribute( 'aria-hidden', 'true' );
		bar.appendChild( svg );
	}
	const barRect = bar.getBoundingClientRect();
	const scRect = scroller.getBoundingClientRect();
	const lift = 84;// room above the cells for the tallest arc
	svg.style.left = `${ scRect.left - barRect.left }px`;
	svg.style.width = `${ scRect.width }px`;
	svg.style.top = `${ scRect.top - barRect.top - lift }px`;
	svg.style.height = `${ scRect.height + lift }px`;
	svg.setAttribute( 'viewBox', `0 0 ${ scRect.width } ${ scRect.height + lift }` );
	svg.replaceChildren();

	const cellAt = i => document.querySelector( `#stepButtons .step-btn[data-step="${ i }"]` );
	const src = cellAt( from );
	if( !src || targets.length === 0 )
		return;
	const anchor = ( cell ) => {
		const r = cell.getBoundingClientRect();
		return [ r.left + r.width / 2 - scRect.left, r.top - scRect.top + lift - 3 ];
	};
	const [ x0, y0 ] = anchor( src );
	const ns = 'http://www.w3.org/2000/svg';
	for( const t of targets )
	{
		const cell = cellAt( t );
		if( !cell )
			continue;
		// Only to steps you can see. An arc to a step scrolled out of the
		// strip is a long diagonal across the sidebar that points nowhere;
		// the readout already counts and lists every target.
		const cr = cell.getBoundingClientRect();
		if( cr.right < scRect.left || cr.left > scRect.right - 20 )
			continue;
		const [ x1, y1 ] = anchor( cell );
		const h = Math.min( lift - 10, 18 + Math.abs( x1 - x0 ) * 0.22 );
		const path = document.createElementNS( ns, 'path' );
		path.setAttribute( 'd', `M ${ x0 } ${ y0 } Q ${ ( x0 + x1 ) / 2 } ${ Math.min( y0, y1 ) - h * 2 } ${ x1 } ${ y1 }` );
		path.setAttribute( 'class', 'copy-arc' );
		svg.appendChild( path );
		const dot = document.createElementNS( ns, 'circle' );
		dot.setAttribute( 'cx', String( x1 ) );
		dot.setAttribute( 'cy', String( y1 ) );
		dot.setAttribute( 'r', '3' );
		dot.setAttribute( 'class', 'copy-arc-end' );
		svg.appendChild( dot );
	}
}

// ⌘C / ⌘V: the keyboard way to copy a step -- copy the current one, step
// somewhere else, paste over it. In memory only; it is a step of this editor,
// not text for another app.
let stepClipboard = null;

function copyCurrentStep()
{
	const seq = currentSequence();
	if( !seq || !Array.isArray( seq.steps[ state.currentStep ] ) )
		return false;
	stepClipboard = seq.steps[ state.currentStep ].slice();
	readoutOverride = `Copied step <b>${ state.currentStep + 1 }</b> (${ stepClipboard.length } slice${ stepClipboard.length === 1 ? '' : 's' }) — ⌘V pastes it over the current step`;
	render();
	readoutOverride = null;
	return true;
}

function pasteOverCurrentStep()
{
	const seq = currentSequence();
	if( !seq || !stepClipboard )
		return false;
	ensureStepArray( seq, state.currentStep );
	if( JSON.stringify( seq.steps[ state.currentStep ] ) === JSON.stringify( stepClipboard ) )
		return false;
	seq.steps[ state.currentStep ] = stepClipboard.slice();
	afterStepEdit( seq );
	return true;
}

// ---------------------------------------------------------------------------
// Play preview
//
// Plays the sequence at a BPM with the plugin's own Echoes / Sustain / Release
// envelope, so what you see here is what Chaser does with Step driven by BPM
// Sync at that rate. Preview only: it writes nothing, and none of these fields
// is sent anywhere -- the real values live on the plugin in Resolume.
//
// previewGate() is ChaserPlugin.cpp's SliceGateAtStep() + HitGate(), line for
// line: look back up to ceil(echoes)+1 steps (capped at the sequence length so
// it can never wrap onto the previous cycle) for the most recent step the
// slice is in; a hit younger than `echoes` steps is fully on; after that the
// final step plays either Sustain/Release (Linear) or the selected envelope's
// samples at t through that step -- and 0 once that step is over, even when
// the curve does not end at 0. Change one, change the other.
// ---------------------------------------------------------------------------

function previewSettings()
{
	const num = ( id, lo, hi, fallback ) => {
		const v = parseFloat( document.getElementById( id ).value );
		return isFinite( v ) ? Math.min( hi, Math.max( lo, v ) ) : fallback;
	};
	return {
		bpm: num( 'bpmInput', 1, 999, 120 ),
		stepsPerBeat: num( 'stepsPerBeatSelect', 1, 4, 1 ),
		echoes: num( 'echoesInput', 0, 8, 0 ),
		sustain: num( 'sustainInput', 0, 1, 0.2 ),
		release: num( 'releaseInput', 0, 1, 0.8 ),
		// The selected curve's 256 samples -- the very array the plugin file
		// carries -- or null for Linear. Saved by name, like the plugins.
		envelopeName: previewEnvelopeName,
		envelope: envelopeByName( previewEnvelopeName ) ? sampleEnvelopeCurve( envelopeByName( previewEnvelopeName ) ) : null,
	};
}

// HitGate() in ChaserPlugin.cpp: one hit, `age` steps old, held for `hold`
// steps, then one final step of fade. Chaser's duration is one step.
function hitGate( age, hold, sustain, release, envelope )
{
	if( age < hold )
		return 1;// still inside the Echoes hold
	const t = ( age - hold ) / 1;
	if( envelope )
		return t < 1 ? sampleEnvelopeAt( envelope, t ) : 0;
	if( t < sustain )
		return 1;
	if( t < release )
		return 1 - ( t - sustain ) / Math.max( release - sustain, 1e-5 );
	return 0;
}

function previewGate( steps, stepValue, sliceName, { echoes, sustain, release, envelope } )
{
	const count = Math.max( 1, steps.length );
	const stepFloor = Math.floor( stepValue );
	const stepFrac = stepValue - stepFloor;
	const holdSteps = Math.max( 0, echoes );
	const windowLength = Math.min( Math.ceil( holdSteps ) + 1, count );
	const s = Math.min( Math.max( sustain, 0 ), 1 );
	const r = Math.max( s, Math.min( Math.max( release, 0 ), 1 ) );
	for( let k = 0; k < windowLength; ++k )
	{
		const check = ( ( ( stepFloor - k ) % count ) + count ) % count;
		const step = steps[ check ];
		if( !step || step.indexOf( sliceName ) < 0 )
			continue;
		// The most recent matching hit wins.
		return hitGate( k + stepFrac, holdSteps, s, r, envelope || null );
	}
	return 0;
}

// Name -> gate 0..1 while playing; null when stopped, and render() then draws
// the plain on/off of the selected step exactly as before.
let previewOpacity = null;
let playStart = null;// { time, step }

// Stopped by everything that changes WHAT it would be previewing (sequence,
// project, mode). It used to keep ticking through all of those, so switching
// to Pixelmap and back found a different step selected than the one left.
function stopPlay()
{
	if( !state.playing )
		return;
	cancelAnimationFrame( state.playTimer );
	state.playTimer = null;
	state.playing = false;
	previewOpacity = null;
	playStart = null;
	renderPlayButton();
	render();
}

function playFrame( now )
{
	if( !state.playing )
		return;
	const seq = currentSequence();
	if( seq && seq.steps.length > 0 )
	{
		const cfg = previewSettings();
		if( !playStart )
			playStart = { time: now, step: state.currentStep };
		const stepsPerSecond = cfg.bpm / 60 * cfg.stepsPerBeat;
		const n = seq.steps.length;
		const value = ( playStart.step + ( now - playStart.time ) / 1000 * stepsPerSecond ) % n;
		const floor = Math.floor( value );
		previewOpacity = new Map();
		for( const s of projectSlices() )
			previewOpacity.set( s.sliceName, previewGate( seq.steps, value, s.sliceName, cfg ) );
		if( floor !== state.currentStep )
		{
			state.currentStep = floor;
			renderStepBar();
		}
		render();
	}
	state.playTimer = requestAnimationFrame( playFrame );
}

function startPlay()
{
	if( state.playing )
		return;
	state.playing = true;
	playStart = null;
	renderPlayButton();
	state.playTimer = requestAnimationFrame( playFrame );
}

function renderPlayButton()
{
	const btn = document.getElementById( 'playBtn' );
	btn.innerHTML = iconHtml( state.playing ? 'stop' : 'play' ) + `<span>${ state.playing ? 'Stop' : 'Play' }</span>`;
	btn.classList.toggle( 'playing', !!state.playing );
	btn.setAttribute( 'aria-pressed', state.playing ? 'true' : 'false' );
}

function togglePlay()
{
	if( state.playing )
		stopPlay();
	else
		startPlay();
}

document.getElementById( 'playBtn' ).addEventListener( 'click', togglePlay );

// A changed BPM restarts the clock from the step on screen, so the preview
// doesn't jump to wherever the new rate would have put it since Play.
document.getElementById( 'envelopeSelect' ).addEventListener( 'change', ( ev ) => {
	previewEnvelopeName = ev.target.value || '';
	renderSustainReleaseState();
	playStart = null;
	storePreviewSettings();
} );

for( const id of [ 'bpmInput', 'stepsPerBeatSelect', 'echoesInput', 'sustainInput', 'releaseInput' ] )
{
	const el = document.getElementById( id );
	el.addEventListener( 'input', () => {
		playStart = null;
		storePreviewSettings();
	} );
	el.addEventListener( 'change', () => {
		playStart = null;
		storePreviewSettings();
	} );
}

const kPreviewKey = 'chaserEditor.preview';

// The preview settings live in a popover (so the step strip keeps the row);
// its summary says the two things worth seeing without opening it -- the
// tempo, and which fade plays -- plus Echoes and the rate when they are not
// the plugin defaults. Rebuilt whenever one of them changes.
function renderPreviewSummary()
{
	const el = document.getElementById( 'previewSummaryText' );
	if( !el )
		return;
	const cfg = previewSettings();
	const esc = escapeHtml;
	const parts = [ `<span class="ps-bpm"><b>${ Math.round( cfg.bpm ) }</b> BPM</span>` ];
	if( cfg.stepsPerBeat !== 1 )
		parts.push( `<span class="ps-extra">${ cfg.stepsPerBeat }/beat</span>` );
	if( cfg.echoes > 0 )
		parts.push( `<span class="ps-extra">echo ${ cfg.echoes }</span>` );
	parts.push( `<span class="ps-env">${ esc( cfg.envelope ? cfg.envelopeName : 'Linear' ) }</span>` );
	el.innerHTML = parts.join( '<span class="ps-sep" aria-hidden="true"> · </span>' );
	const summary = document.getElementById( 'previewSummary' );
	if( summary )
		summary.setAttribute( 'aria-label', `Preview settings: ${ Math.round( cfg.bpm ) } BPM, ${ cfg.stepsPerBeat } per beat, Echoes ${ cfg.echoes }, envelope ${ cfg.envelope ? cfg.envelopeName : 'Linear' }` );
}

function storePreviewSettings()
{
	renderPreviewSummary();
	try
	{
		const { envelope, ...saved } = previewSettings();
		void envelope;// the samples are derived; only the name is a setting
		localStorage.setItem( kPreviewKey, JSON.stringify( saved ) );
	}
	catch ( e )
	{
		// Per-viewer convenience only.
	}
}

// Preview settings and the auto-advance tick are per-viewer conveniences, so
// they live in localStorage, and the page works the same when it is empty or
// unavailable.
function restoreViewerSettings()
{
	try
	{
		const saved = JSON.parse( localStorage.getItem( kPreviewKey ) || 'null' );
		if( saved && typeof saved === 'object' )
		{
			const set = ( id, v ) => {
				if( typeof v === 'number' && isFinite( v ) )
					document.getElementById( id ).value = String( v );
			};
			set( 'bpmInput', saved.bpm );
			set( 'stepsPerBeatSelect', saved.stepsPerBeat );
			set( 'echoesInput', saved.echoes );
			set( 'sustainInput', saved.sustain );
			set( 'releaseInput', saved.release );
			if( typeof saved.envelopeName === 'string' )
				previewEnvelopeName = saved.envelopeName;
		}
		document.getElementById( 'autoAdvanceCheckbox' ).checked = localStorage.getItem( kAutoAdvanceKey ) === '1';
	}
	catch ( e )
	{
		// Defaults from index.html stand.
	}
	renderPreviewSummary();
}

function goToStep( index )
{
	const seq = currentSequence();
	if( !seq || index < 0 || index >= seq.steps.length )
		return;
	state.currentStep = index;
	playStart = null;
	renderStepBar();
	render();
}

// ---------------------------------------------------------------------------
// Keyboard
//
//   Everywhere  ⌘Z undo, ⇧⌘Z redo (Ctrl+Z / Ctrl+Shift+Z / Ctrl+Y off a Mac)
//   Sequences   ←/→ previous/next step (wrapping, like Play does)
//               ⇧← / ⇧→ move the current step left/right
//               1–9 jump to step N
//               + or Insert  insert an empty step after the current one
//               ⌘D / Ctrl+D  duplicate the current step
//               ⌘C / ⌘V  copy the current step / paste it over the current one
//               ⌥→ / ⌥←  append a step / remove the last one
//               Delete / Backspace  delete the current step (⌘Z restores it)
//               Space play/stop (on keyup -- a held Space pans), Esc stop
//   Both        ⌘+ / ⌘− / ⌘0 zoom in / out / fit; Space+drag pans
//   Pixelmap    Esc clears the selection (back to editing the defaults)
//
// Never while typing -- the inspector and the dropdowns need these keys
// themselves -- never while a dialog is open, and the plain keys never with
// ⌘/Ctrl/Alt held, so ⌘R, ⌘1 and friends keep meaning what the app and the
// browser say they mean.
//
// In the app, ⌘Z reaches this handler BEFORE the native Edit menu: WKWebView
// gives the page the key first and only resends it to the menu when the page
// did not preventDefault (checked with a probe app; see Chaser/CLAUDE.md).
// ---------------------------------------------------------------------------

function isTypingTarget( el )
{
	if( !el )
		return false;
	const tag = el.tagName;
	return tag === 'INPUT' || tag === 'SELECT' || tag === 'TEXTAREA' || el.isContentEditable;
}

window.addEventListener( 'keydown', ( ev ) => {
	if( !( ev.metaKey || ev.ctrlKey ) || ev.altKey || ev.defaultPrevented )
		return;
	if( isDialogOpen() || isTextEntry( ev.target ) )
		return;// a text field keeps its own native undo
	const key = ev.key.toLowerCase();
	if( key === 'z' )
	{
		ev.preventDefault();
		if( ev.shiftKey )
			redo();
		else
			undo();
	}
	else if( key === 'y' && ev.ctrlKey && !ev.metaKey )
	{
		ev.preventDefault();
		redo();
	}
	else if( key === 'd' && !ev.shiftKey && state.mode === 'sequences' )
	{
		// ⌘D is "bookmark" in a browser; here it duplicates the step.
		ev.preventDefault();
		duplicateStep();
	}
	else if( key === '=' || key === '+' || ev.code === 'NumpadAdd' )
	{
		// The browser's page zoom otherwise. The app has no zoom menu, so
		// there it would do nothing at all.
		ev.preventDefault();
		zoomCentre( 1.25 );
	}
	else if( key === '-' || key === '_' || ev.code === 'NumpadSubtract' )
	{
		ev.preventDefault();
		zoomCentre( 1 / 1.25 );
	}
	else if( key === '0' || ev.code === 'Numpad0' )
	{
		ev.preventDefault();
		resetView();
	}
	else if( ( key === 'c' || key === 'v' ) && !ev.shiftKey && state.mode === 'sequences' )
	{
		// Only when no text is selected on the page: ⌘C over a selected
		// help text must still copy that text.
		const sel = typeof window.getSelection === 'function' ? window.getSelection() : null;
		if( sel && !sel.isCollapsed && String( sel ).length > 0 )
			return;
		ev.preventDefault();
		if( key === 'c' )
			copyCurrentStep();
		else
			pasteOverCurrentStep();
	}
} );

// ⌥→ appends a step, ⌥← removes the last one -- growing or trimming the
// sequence without leaving the keyboard. ⇧←/⇧→ (move the step) are untouched.
window.addEventListener( 'keydown', ( ev ) => {
	if( !ev.altKey || ev.metaKey || ev.ctrlKey || ev.shiftKey || ev.defaultPrevented )
		return;
	if( isDialogOpen() || isTypingTarget( ev.target ) || state.mode !== 'sequences' )
		return;
	if( ev.key === 'ArrowRight' )
	{
		ev.preventDefault();
		appendStep();
	}
	else if( ev.key === 'ArrowLeft' )
	{
		ev.preventDefault();
		if( !ev.repeat )// a held key must not eat the whole sequence
			removeLastStep();
	}
} );

// Space: a tap plays/stops, a hold turns the canvas into a hand for panning.
// Play therefore fires on keyup, and only when the hold was not used to drag.
window.addEventListener( 'keyup', ( ev ) => {
	if( ev.key !== ' ' || !spaceHeld )
		return;
	const panned = spacePanned;
	spaceHeld = false;
	spacePanned = false;
	updateCanvasCursor();
	ev.preventDefault();
	if( panned || !( state.mode === 'sequences' || state.mode === 'factory' ) || isDialogOpen() || isTypingTarget( ev.target ) )
		return;
	togglePlay();
} );

window.addEventListener( 'keydown', ( ev ) => {
	if( ev.metaKey || ev.ctrlKey || ev.altKey || ev.defaultPrevented )
		return;
	if( isDialogOpen() || isTypingTarget( ev.target ) )
		return;

	if( ev.key === ' ' )
	{
		// preventDefault also stops Space from "clicking" whichever button
		// has focus -- with focus on Play itself, that would toggle twice.
		// Play/stop itself happens on keyup (see above), so a held Space can
		// pan instead.
		ev.preventDefault();
		if( !ev.repeat && !spaceHeld )
		{
			spaceHeld = true;
			spacePanned = false;
			updateCanvasCursor();
		}
		return;
	}

	if( state.mode === 'pixelmap' )
	{
		if( ev.key === 'Escape' && state.selection.length > 0 )
		{
			ev.preventDefault();
			setSelection( [] );
		}
		return;
	}
	// Envelopes and Directions have their own keys (envelopes.js,
	// directions.js) and no steps on screen; Views has no steps either.
	if( state.mode === 'envelopes' || state.mode === 'directions' || state.mode === 'views' )
		return;

	const seq = currentSequence();
	if( ( ev.key === 'ArrowUp' || ev.key === 'ArrowDown' ) && !ev.shiftKey )
	{
		// Gor/dol menja sekvenco, kot v Hybrid Chaserju.
		ev.preventDefault();
		stepSequence( ev.key === 'ArrowDown' ? 1 : -1 );
	}
	else if( ( ev.key === 'ArrowLeft' || ev.key === 'ArrowRight' ) && ev.shiftKey )
	{
		ev.preventDefault();
		moveStep( ev.key === 'ArrowRight' ? 1 : -1 );
	}
	else if( ev.key === 'ArrowLeft' || ev.key === 'ArrowRight' )
	{
		if( !seq || seq.steps.length === 0 )
			return;
		ev.preventDefault();
		const n = seq.steps.length;
		goToStep( ( state.currentStep + ( ev.key === 'ArrowRight' ? 1 : n - 1 ) ) % n );
	}
	else if( ev.key.length === 1 && ev.key >= '1' && ev.key <= '9' )
	{
		ev.preventDefault();
		goToStep( Number( ev.key ) - 1 );
	}
	else if( ev.key === '+' || ev.key === 'Insert' )
	{
		ev.preventDefault();
		insertStepAfter();
	}
	else if( ( ev.key === 'Delete' || ev.key === 'Backspace' ) && state.mode === 'sequences' )
	{
		// Sequences only: in the Factory these keys delete a grid border
		// (factory.js) and must never take a step with them.
		ev.preventDefault();
		if( !ev.repeat )// a held key must not eat the whole sequence
			deleteStep();
	}
	else if( ev.key === 'Escape' && state.playing )
	{
		ev.preventDefault();
		stopPlay();
	}
} );

window.addEventListener( 'resize', resizeCanvas );
// The canvas also changes size with no window resize at all -- the step bar
// above it gains or loses a horizontal scrollbar as steps are added -- which
// left the drawing stretched and the hit test off. Follow the element itself.
if( typeof ResizeObserver === 'function' )
{
	new ResizeObserver( () => {
		if( canvas.width !== Math.floor( canvas.clientWidth * devicePixelRatio ) ||
			canvas.height !== Math.floor( canvas.clientHeight * devicePixelRatio ) )
			resizeCanvas();
	} ).observe( canvas );
	// The envelope graph has a canvas of its own, sized the same way.
	new ResizeObserver( () => {
		if( state.mode === 'envelopes' && ( envCanvas.width !== Math.floor( envCanvas.clientWidth * devicePixelRatio ) ||
			envCanvas.height !== Math.floor( envCanvas.clientHeight * devicePixelRatio ) ) )
			resizeEnvCanvas();
	} ).observe( envCanvas );
}

// A script that fails to load leaves its functions undefined, and the first
// call throws somewhere inside init() -- which produces an empty window with
// no projects, no slices and dead buttons, and nothing on screen to explain
// it. That happened for real: a long-running server 404'd pixelmap.js and
// inspector.js after they were split out of app.js. Same rule as the plugins'
// file reloads (see Chaser/CLAUDE.md): never fail silently.
function missingDependency()
{
	for( const [ name, fn ] of [
		[ 'pixelmap.js', 'newPixelmapState' ],
		[ 'inspector.js', 'renderInspector' ],
		[ 'dialog.js', 'uiPrompt' ],
		[ 'factory.js', 'factoryGenerate' ],
		[ 'envelopes.js', 'sampleEnvelopeCurve' ],
		[ 'directions.js', 'normaliseDirections' ],
		[ 'monitor.js', 'startMonitor' ],
		[ 'import.js', 'planImport' ],
	] )
		if( typeof window[ fn ] !== 'function' )
			return name;
	return null;
}

async function init()
{
	const missing = missingDependency();
	if( missing )
	{
		const message =
			`The editor could not load "${ missing }".\n\n` +
			'That usually means the server is an older process that predates the file. ' +
			'Quit the app and run "chaser restart", then reopen it.';
		ctx.fillStyle = '#ff5c6c';
		ctx.font = '15px "Noto Sans", sans-serif';
		ctx.textAlign = 'center';
		ctx.textBaseline = 'middle';
		ctx.fillText( `Could not load ${ missing } — run "chaser restart"`, canvas.clientWidth / 2, 40 );
		// Native on purpose: the file that failed may be dialog.js itself.
		// This is the one reason the app keeps its WKUIDelegate alert.
		if( typeof uiAlert === 'function' )
			uiAlert( message );
		else
			alert( message );
		return;
	}

	await loadState();
	// Only now may anything be written to disk. Set after loadState() returns,
	// never before: a throw partway through must leave saving disabled.
	stateLoaded = true;

	// First run migrates an existing ChaserSequences.json into a project;
	// write it out straight away so the two files agree from the start.
	renderProjectSelect();
	renderSourceSelect();
	renderSequenceList();
	renderSliceList();
	renderStepBar();
	renderExportInfo();
	renderPluginMode();
	restoreViewerSettings();
	restoreLabelMode();
	renderViewControls();
	renderEnvelopeList();
	// Delovni pogled, ki si ga je zapomnil odprti projekt.
	state.lensView = storedLensView();
	setMode( 'sequences' );
	resizeCanvas();
	// Pri pokvarjeni datoteki projektov NI samodejnega shranjevanja ob zagonu:
	// najprej glasno opozorilo, nova datoteka nastane sele ob prvem urejanju.
	if( projectsCorrupt )
	{
		await warnProjectsCorrupt( projectsCorrupt, false );
		// Blokirano shranjevanje mora biti vidno tudi po zaprtju dialoga.
		if( savingBlockedReason() )
			showSaveError( savingBlockedReason() );
	}
	else
		await saveState();
	// Undo starts from the document as loaded (plus whatever lazy defaults
	// rendering just attached), never from an empty one.
	resetUndoHistory();

	setInterval( pollLiveMtime, 5000 );
	// Read-only, and never a write path: what Resolume's instances report.
	startMonitor();
}

init();
