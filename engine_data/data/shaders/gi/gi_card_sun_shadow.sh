#ifndef GI_CARD_SUN_SHADOW_SH_HEADER_GUARD
#define GI_CARD_SUN_SHADOW_SH_HEADER_GUARD

/*
 * The cards' sun shadow mask (Detail Sun Shadows, gi_settings::scene_settings::detail_sun_shadows):
 * cs_gi_card_sun_shadow traces the placed meshes' own distance fields toward the scene's sun from every texel of the
 * direct lighting's tiles and stores how much of the sun reaches it, which cs_gi_card_lighting's detail_sun variant
 * reads in place of its global distance field shadow ray for that light. A byte per texel, four texels a word,
 * GI_SUN_SHADOW_TILE_WORDS words per tile in the order of the direct lighting's tiles (the tile index of a dispatch:
 * its first tile + its group).
 */

/// The words of a tile's mask: 64 texels at a byte each (gi_surface_cache.cpp sun_shadow_tile_words).
#define GI_SUN_SHADOW_TILE_WORDS 16
/// A directional light's shadow ray length (the GI's max trace distance, 200 m).
#define GI_DIRECTIONAL_SHADOW_DISTANCE 200.0

/// The word of texel @p local_index (row-major in its 8 x 8 tile) of tile @p tile_index.
int GiSunShadowWord(int tile_index, int local_index)
{
	return tile_index * GI_SUN_SHADOW_TILE_WORDS + local_index / 4;
}

/// The bit the byte of texel @p local_index starts at in its word.
uint GiSunShadowShift(int local_index)
{
	return uint(local_index - (local_index / 4) * 4) * 8u;
}

#endif // GI_CARD_SUN_SHADOW_SH_HEADER_GUARD
