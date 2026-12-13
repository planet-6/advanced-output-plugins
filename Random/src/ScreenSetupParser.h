#pragma once
#include <string>
#include <vector>

// One entry per Resolume Advanced Output Slice, parsed straight from the
// ScreenSetup XML Resolume itself keeps up to date on disk (there is no
// live FFGL/Resolume API for this -- see Random/CLAUDE.md). Coordinates are
// in composition-pixel space, read from <InputRect> specifically (NOT
// <OutputRect>) -- InputRect is "which part of my Resolume composition
// feeds this slice," the same space RandomPlugin already uses for
// CanvasSizePx. OutputRect/Warper describe the physical LED-panel side
// (can differ wildly from the input in an advanced, stacked/rotated
// multi-screen setup) and are never read.
//
// InputRect itself can be genuinely rotated -- confirmed on a real rig via
// its `orientation` attribute (radians) and 4 non-axis-aligned vertices --
// so the 4 vertices are kept in original order (x0,y0..x3,y3), not
// collapsed into an axis-aligned box. minX/minY/maxX/maxY is still kept as
// a convenience bounding box (useful for canvas fit/composition-size
// sanity checks) but must NOT be used for point-in-slice testing -- use
// the 4 vertices with a proper point-in-quad test instead.
struct SliceInfo
{
	std::string screenName;
	std::string sliceName;

	// InputRect's 4 vertices in the order Resolume stores them, composition-pixel space.
	float x0 = 0.0f, y0 = 0.0f;
	float x1 = 0.0f, y1 = 0.0f;
	float x2 = 0.0f, y2 = 0.0f;
	float x3 = 0.0f, y3 = 0.0f;

	// Convenience bounding box of the 4 vertices above -- NOT for
	// point-in-slice testing (see comment above).
	float minX = 0.0f, minY = 0.0f, maxX = 0.0f, maxY = 0.0f;
};

// Parses ScreenSetup XML at `path`. Never throws, never crashes on
// malformed input -- every failure degrades to "skip this element" (see
// ScreenSetupParser.cpp for the exact per-case fallback list). Returns
// false only when the file itself couldn't be loaded/parsed at all; a
// valid-but-empty <screens> still returns true with an empty outSlices.
// outCompWidth/outCompHeight are filled from <CurrentCompositionTextureSize>
// (0 if missing) for the caller to sanity-check against the *live* FFGL
// viewport size and warn on mismatch (e.g. composition resized without
// resaving Advanced Output) -- actual per-frame pixel math always uses the
// live viewport size, never these values.
//
// Handles both shapes Resolume writes -- <ScreenSetup> at the root
// (Preferences/AdvancedOutput.xml) and <XmlState><ScreenSetup> (a saved
// screen setup preset) -- and follows the `presetFile` pointer that
// AdvancedOutput.xml collapses to once you load a named setup.
//
// outGeometryPath (optional) receives the file the slices actually came
// from, which is NOT `path` when a presetFile was followed. Callers that
// mtime-gate their reloads must watch that file too, or edits to the preset
// go unnoticed.
//
// outMissingPreset (neobvezno): ce datoteka kaze na presetFile, ki ga ni v
// nobeni od znanih map, parser se vedno vrne true s praznim seznamom (to je
// namerno, 0 rezin -> passthrough), a tu pove, KATERI preset manjka in katere
// poti je preizkusil. Tako klicatelj lahko zapise razlog v log namesto
// dvoumnega "loaded 0 slice(s)" in spremlja te poti, da se popravi sam,
// ko preset nastane.
struct MissingPresetInfo
{
	std::string                presetName;// prazno = nic ne manjka
	std::vector< std::string > triedPaths;
};

bool ParseScreenSetupXml( const std::string& path,
                           std::vector< SliceInfo >& outSlices,
                           float& outCompWidth,
                           float& outCompHeight,
                           std::string* outGeometryPath = nullptr,
                           MissingPresetInfo* outMissingPreset = nullptr );
