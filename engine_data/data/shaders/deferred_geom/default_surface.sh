#ifndef DEFAULT_SURFACE_SH_HEADER_GUARD
#define DEFAULT_SURFACE_SH_HEADER_GUARD

/*
 * What a graph material draws while its own shader is not compiled for the renderer: the Standard material's default
 * surface (engine:/data/materials/standard.mat) as a graph's evaluate_material. The raster's stand-in
 * (fs_deferred_geom.eshader) and the reference path tracer's (path_tracer/fs_pt_default_surface.eshader) include it
 * before their main. Every material is a graph; this is the stand-in, not a material of its own.
 */

// The Standard material's defaults (standard_surface in standard_material.h): a white, slightly rough dielectric.
#define DEFAULT_SURFACE_BASE_COLOR 1.0
#define DEFAULT_SURFACE_ROUGHNESS 0.3

void evaluate_material(MaterialInputs i, inout MaterialSurface s)
{
	s.base_color = vec3_splat(DEFAULT_SURFACE_BASE_COLOR);
	s.roughness = DEFAULT_SURFACE_ROUGHNESS;
}

#endif // DEFAULT_SURFACE_SH_HEADER_GUARD
