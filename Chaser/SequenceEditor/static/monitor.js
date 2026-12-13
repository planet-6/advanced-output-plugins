// Monitor: what the plugin instances in Resolume say they are playing.
// Loaded BEFORE app.js (init() checks it in missingDependency()); touches
// app.js's names only inside functions.
//
// Every running instance rewrites one small file about once a second,
//   ~/Documents/Resolume Arena/Preferences/ChaserStatus/<plugin>-<pid>-<instance>.json
//   { plugin, instance, pid, project ("" = Active (editor)), view, sequence,
//     pattern, envelope, step, stepIndex, stepCount, slices, geometryFile,
//     updatedAt }
// and GET /api/status hands back the ones written in the last 5 s. Read-only
// end to end: nothing here can change what Resolume plays, so none of it goes
// near saveState() and none of it is part of the document or the undo.
//
// Polled every 500 ms, and ONLY while the window is visible: a hidden editor
// has nobody to show it to, and the app sits next to Resolume all show long.

const kMonitorPollMs = 500;
// An older server process (static/ is served per request, the server is not)
// answers 404. Asking again twice a second would be noise; once in a while is
// enough to notice the app was restarted.
const kMonitorRetryMs = 10000;

const monitor = {
	instances: [],// live: reported within the last 5 s
	idle: [],// stale, but their Resolume is still running: not rendered right now
	liveGeometry: '',
	available: null,// null = not asked yet, false = this server has no /api/status
	timer: null,
	started: false,
	renderedKey: '',
	playheadKey: '',
};

function monitorVisible()
{
	return typeof document.visibilityState !== 'string' || document.visibilityState !== 'hidden';
}

function scheduleMonitorPoll( delay )
{
	clearTimeout( monitor.timer );
	monitor.timer = null;
	if( !monitor.started || !monitorVisible() )
		return;
	monitor.timer = setTimeout( pollMonitor, delay );
}

async function pollMonitor()
{
	let delay = kMonitorPollMs;
	try
	{
		const res = await fetch( '/api/status' );
		if( res.ok && res.status !== 404 )
		{
			const data = await res.json();
			monitor.available = !!( data && Array.isArray( data.instances ) );
			monitor.instances = monitor.available ? data.instances : [];
			monitor.idle = monitor.available && Array.isArray( data.idle ) ? data.idle : [];
			monitor.liveGeometry = data && typeof data.liveGeometry === 'string' ? data.liveGeometry : '';
		}
		else
		{
			monitor.available = false;
			monitor.instances = [];
			monitor.idle = [];
			delay = kMonitorRetryMs;
		}
	}
	catch ( e )
	{
		// Server restarted or gone: say nothing is reporting, try again.
		monitor.instances = [];
		monitor.idle = [];
		delay = kMonitorRetryMs / 5;
	}
	renderMonitor();
	scheduleMonitorPoll( delay );
}

function startMonitor()
{
	monitor.started = true;
	pollMonitor();
}

document.addEventListener( 'visibilitychange', () => {
	if( monitorVisible() )
		scheduleMonitorPoll( 0 );
	else
		scheduleMonitorPoll();// clears the timer
} );

// ---------------------------------------------------------------------------
// Reading an instance against the editor's projects
// ---------------------------------------------------------------------------

// "" is the plugins' "Active (editor)" entry, i.e. ChaserSequences.json,
// which holds the PUBLISHED project -- in Hold not necessarily the open one.
function monitorProjectName( inst )
{
	return inst.project ? inst.project : ( state.publishedProject || ( project() ? project().name : '' ) );
}

function monitorProject( inst )
{
	const name = monitorProjectName( inst );
	return state.projects.find( p => p.name === name ) || null;
}

function baseName( path )
{
	return String( path || '' ).split( /[\\/]/ ).pop();
}

// What the instance plays against what the editor has for that wall. Two
// things can disagree, and both look on the wall like "the plugin is playing
// the wrong slices": the screen setup file it reads, and how many slices it
// found. The slice count is accepted against the whole snapshot or against
// All (minus hidden), whichever the plugin counts.
function monitorMismatch( inst )
{
	// A plugin that reports no project (Delayer) plays no wall to compare.
	if( typeof inst.project !== 'string' )
		return null;
	const p = monitorProject( inst );
	if( !p )
		return inst.project ? `the editor has no project "${ inst.project }"` : null;
	const out = [];
	if( inst.geometryFile )
	{
		const expected = p.source ? p.source : baseName( monitor.liveGeometry );
		if( expected && baseName( inst.geometryFile ).toLowerCase() !== expected.toLowerCase() )
			out.push( `reads ${ baseName( inst.geometryFile ) }, the project's slices come from ${ expected }` );
	}
	if( typeof inst.slices === 'number' && p.slices.length > 0 )
	{
		const visible = p.slices.filter( s => p.hiddenSlices.indexOf( s.sliceName ) < 0 ).length;
		if( inst.slices !== p.slices.length && inst.slices !== visible )
			out.push( `${ inst.slices } slices, the project's snapshot has ${ p.slices.length }` );
	}
	return out.length > 0 ? out.join( '; ' ) : null;
}

function monitorDisplayName( inst )
{
	const plugin = inst.plugin || 'Plugin';
	const full = /^planet 6\b/i.test( plugin ) ? plugin : `Planet 6 ${ plugin }`;
	return typeof inst.instance === 'number' ? `${ full } #${ inst.instance }` : full;
}

// "Planet 6 Chaser #3 · HalaTivoli · Sequence 1 · step 7/16 · 80 slices"
// Every plugin writes a different subset (Sampler: project, view, slices,
// geometry only; Random: a running selection count instead of a step and no
// step count; Bumper: no step value), so each part is said only when its
// field is there -- a missing field is not a zero.
function monitorLine( inst )
{
	const parts = [ monitorDisplayName( inst ) ];
	if( typeof inst.project === 'string' )
		parts.push( inst.project ? inst.project : `Active (${ monitorProjectName( inst ) || 'editor' })` );
	if( inst.view )
		parts.push( `view ${ inst.view }` );
	if( inst.mode )
		parts.push( inst.mode );
	if( inst.pattern && inst.pattern !== 'Off' )
		parts.push( inst.pattern );
	else if( inst.sequence )
		parts.push( inst.sequence );
	if( typeof inst.stepIndex === 'number' && typeof inst.stepCount === 'number' && inst.stepCount > 0 )
		parts.push( `step ${ inst.stepIndex + 1 }/${ inst.stepCount }` );
	if( typeof inst.selected === 'number' )
		parts.push( `${ inst.selected } lit` );
	// Plugin javi allHidden, ko so skrite vse nalozene rezine. Kaj se takrat
	// vidi, je odvisno od plugina (Chaser crno, Delayer s Show Original klip,
	// Outliner nic), zato nevtralno besedilo. Samo "0 slices" tega ne loci
	// od "nic nalozeno".
	if( inst.allHidden )
		parts.push( 'all slices hidden' );
	else if( typeof inst.slices === 'number' )
		parts.push( `${ inst.slices } slices` );
	return parts.join( ' · ' );
}

// Step indexes the open project's CURRENT sequence is being played at right
// now: instances on this project, on this sequence, with no Pattern over it.
function monitorLiveSteps( seq )
{
	const out = new Set();
	const p = project();
	if( !p || !seq )
		return out;
	for( const inst of monitor.instances )
	{
		if( monitorProjectName( inst ) !== p.name )
			continue;
		if( inst.pattern && inst.pattern !== 'Off' )
			continue;
		if( inst.sequence !== seq.name || typeof inst.stepIndex !== 'number' )
			continue;
		// One that Differs plays another wall's slices (or another
		// screen setup): its step would be drawn on slices it isn't lighting.
		if( monitorMismatch( inst ) )
			continue;
		if( inst.stepIndex >= 0 && inst.stepIndex < seq.steps.length )
			out.add( inst.stepIndex );
	}
	return out;
}

// ---------------------------------------------------------------------------
// The strip in the work bar and its panel
// ---------------------------------------------------------------------------

function renderMonitor()
{
	const count = document.getElementById( 'monitorCount' );
	const warn = document.getElementById( 'monitorWarn' );
	const list = document.getElementById( 'monitorList' );
	const note = document.getElementById( 'monitorNote' );
	if( !count || !list )
		return;

	const byName = ( a, b ) =>
		String( a.plugin ).localeCompare( String( b.plugin ) ) || ( a.instance || 0 ) - ( b.instance || 0 ) || ( a.pid || 0 ) - ( b.pid || 0 );
	const live = monitor.instances.slice().sort( byName );
	const idle = monitor.idle.slice().sort( byName );
	// Live first, then the idle ones: in the composition, not rendered now.
	const instances = live.concat( idle );
	const mismatches = instances.map( monitorMismatch );
	const nWarn = mismatches.filter( Boolean ).length;
	// Idle ages tick every poll; rounded to 10 s so the list is not rebuilt
	// (and a hovered row's tooltip lost) twice a second.
	const key = JSON.stringify( [ monitor.available, instances.map( monitorLine ), idle.map( i => Math.round( ( i.age || 0 ) / 10 ) ), mismatches, state.activeIndex ] );

	if( key !== monitor.renderedKey )
	{
		monitor.renderedKey = key;
		const n = live.length;
		count.innerHTML = monitor.available === false
			? 'Off'
			: `${ n }<span class="unit"> playing</span>`;
		const summary = document.getElementById( 'monitorSummary' );
		summary.title = monitor.available === false
			? 'Monitor: this server is too old to read the plugins\' status - quit the app (⌘Q) and reopen it'
			: `${ n } plugin instance${ n === 1 ? '' : 's' } rendering in Resolume${ idle.length ? `, ${ idle.length } idle` : '' }${ nWarn ? ` · ${ nWarn } not matching the editor` : '' }`;
		summary.setAttribute( 'aria-label', summary.title );
		warn.classList.toggle( 'stale', nWarn > 0 );
		warn.textContent = nWarn === 1 ? 'Check 1' : `Check ${ nWarn }`;

		list.innerHTML = '';
		instances.forEach( ( inst, i ) => {
			const li = document.createElement( 'li' );
			li.className = 'monitor-row' + ( mismatches[ i ] ? ' mismatch' : '' ) + ( inst.idle ? ' idle' : '' );
			const line = document.createElement( 'span' );
			line.className = 'monitor-line';
			line.textContent = monitorLine( inst );
			li.appendChild( line );
			if( inst.idle )
			{
				// Said in words: a plugin only reports while it is rendered,
				// so a silent one is in the composition but not on screen.
				const stamp = document.createElement( 'span' );
				stamp.className = 'stamp';
				const s = Math.round( inst.age || 0 );
				stamp.textContent = `Idle · not rendered for ${ s < 120 ? s + ' s' : Math.round( s / 60 ) + ' min' }`;
				li.appendChild( stamp );
			}
			if( mismatches[ i ] )
			{
				const stamp = document.createElement( 'span' );
				stamp.className = 'stamp stamp-warn';
				stamp.textContent = `Differs: ${ mismatches[ i ] }`;
				li.appendChild( stamp );
			}
			li.title = `${ inst.file || '' }${ inst.geometryFile ? `\nGeometry: ${ inst.geometryFile }` : '' }${ inst.envelope ? `\nEnvelope: ${ inst.envelope }` : '' }`;
			list.appendChild( li );
		} );
		if( monitor.available === false )
			note.textContent = 'This server process predates the Monitor. Quit the app (⌘Q) and reopen it.';
		else if( instances.length === 0 )
			note.textContent = 'No plugin instance has reported. Instances report about once a second while Resolume renders them.';
		else if( n === 0 )
			note.textContent = 'Nothing is rendering right now. Idle instances are in the composition but not on a playing layer or clip.';
		else
			note.textContent = nWarn > 0
				? 'An instance that differs is playing slices other than the ones drawn here: Refresh the project, or check which screen setup Arena has loaded.'
				: 'The step an instance plays on the open sequence is outlined on the wall and underlined in the step strip.';
	}

	// The playhead on the wall and in the strip, redrawn only when it moved.
	const seq = currentSequence();
	const steps = [ ...monitorLiveSteps( seq ) ].sort( ( a, b ) => a - b );
	const playKey = JSON.stringify( [ state.activeIndex, seq ? seq.name : '', steps ] );
	if( playKey !== monitor.playheadKey )
	{
		monitor.playheadKey = playKey;
		if( state.mode === 'sequences' || state.mode === 'factory' )
		{
			renderStepBar();
			render();
		}
	}
}

// Called from render() in Sequences and Factory: the slices of the step an
// instance is playing right now get an inner ring in plain ink. Deliberately
// no signal colour -- it is a POSITION (where the show is), not a state of
// the slice: mint already says lit and white selected (an outline with a
// wash). So it differs from the edit step in shape (an inset ring, on
// lit and unlit panels alike) rather than in hue.
function drawMonitorPlayhead( ordered )
{
	const seq = currentSequence();
	const live = monitorLiveSteps( seq );
	if( live.size === 0 )
		return;
	const names = new Set();
	for( const i of live )
		for( const n of seq.steps[ i ] || [] )
			names.add( n );
	const k = devicePixelRatio;
	ctx.save();
	ctx.strokeStyle = STAGE.playhead;
	ctx.lineWidth = 6 * k;
	for( const { s, pts } of ordered )
	{
		if( !names.has( s.sliceName ) )
			continue;
		ctx.save();
		ctx.beginPath();
		ctx.moveTo( pts[ 0 ][ 0 ], pts[ 0 ][ 1 ] );
		for( let i = 1; i < pts.length; ++i )
			ctx.lineTo( pts[ i ][ 0 ], pts[ i ][ 1 ] );
		ctx.closePath();
		ctx.clip();
		// Twice the width of the ring, clipped to the slice: an INNER ring
		// that never spills onto the neighbour.
		ctx.stroke();
		ctx.strokeStyle = STAGE.gap;
		ctx.lineWidth = 2 * k;
		ctx.stroke();
		ctx.restore();
	}
	ctx.restore();
}
