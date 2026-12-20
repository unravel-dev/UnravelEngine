using System;
using System.Runtime.CompilerServices;

namespace Unravel.Core
{

/// <summary>
/// Loads and resolves assets by key or unique identifier.
/// </summary>
public class Assets
{
    /// <summary>
    /// Loads an asset of type <typeparamref name="T"/> by asset key.
    /// </summary>
    /// <typeparam name="T">The asset type to load.</typeparam>
    /// <param name="key">
    /// The asset key (protocol path or project key). The type-specific extension
    /// may be omitted (e.g. <c>app:/data/key</c> for a <c>.spfb</c> scene).
    /// </param>
    /// <returns>A new asset handle for the resolved asset.</returns>
    public static T GetAsset<T>(string key) where T : Asset<T>, new()
    {
        var asset_uid = internal_m2n_get_asset_by_key(key, typeof(T));
        T asset = new T();
        asset.uid = asset_uid;
        asset.OnResolved();
        return asset;
    }

    /// <summary>
    /// Loads an asset of type <typeparamref name="T"/> by unique identifier.
    /// </summary>
    /// <typeparam name="T">The asset type to load.</typeparam>
    /// <param name="uid">The asset unique identifier.</param>
    /// <returns>A new asset handle for the resolved asset.</returns>
    public static T GetAsset<T>(Guid uid) where T : Asset<T>, new()
    {
        var asset_uid = internal_m2n_get_asset_by_uuid(uid, typeof(T));
        T asset = new T();
        asset.uid = asset_uid;
        asset.OnResolved();
        return asset;
    }

    /// <summary>
    /// Starts loading an asset of type <typeparamref name="T"/> by asset key and returns at once. Await
    /// <see cref="AssetLoad.WaitAsync"/>, or read <see cref="AssetLoad.progress"/>, then use
    /// <see cref="AssetLoad{T}.asset"/>: with <see cref="LoadStrategy.All"/> nothing it uses is waited for then, so
    /// instantiating a large prefab waits for no file. Making its entities still takes the frame that instantiates it.
    /// <see cref="GetAsset{T}(string)"/> starts the same load of the asset's own file and returns too; what it uses is
    /// waited for where it is first used.
    /// </summary>
    /// <typeparam name="T">The asset type to load.</typeparam>
    /// <param name="key">The asset key, as <see cref="GetAsset{T}(string)"/> takes it.</param>
    /// <param name="strategy">What loads before the load is done: by default the asset and everything it names, and
    /// what those name in turn.</param>
    /// <returns>The load; <see cref="AssetLoad.error"/> says why when it fails.</returns>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="strategy"/> is not a strategy.</exception>
    /// <example><code>
    /// AssetLoad&lt;Prefab&gt; load = Assets.GetAssetAsync&lt;Prefab&gt;("app:/data/boss.pfb");
    /// await load.WaitAsync(destroyCancellationToken);
    /// Scene.Instantiate(load.asset);
    /// </code></example>
    public static AssetLoad<T> GetAssetAsync<T>(string key, LoadStrategy strategy = LoadStrategy.All)
        where T : Asset<T>, new()
    {
        byte checkedStrategy = AssetLoad.CheckStrategy(strategy);
        // The load starts from the id GetAsset resolved the key to, so a key with no asset is reported once.
        T asset = GetAsset<T>(key);
        return new AssetLoad<T>(internal_m2n_load_asset_async_uid(asset.uid, typeof(T), checkedStrategy), strategy, asset);
    }

    /// <summary>
    /// Starts loading an asset of type <typeparamref name="T"/> by unique identifier and returns at once. See
    /// <see cref="GetAssetAsync{T}(string, LoadStrategy)"/>.
    /// </summary>
    /// <typeparam name="T">The asset type to load.</typeparam>
    /// <param name="uid">The asset unique identifier.</param>
    /// <param name="strategy">What loads before the load is done.</param>
    /// <returns>The load; <see cref="AssetLoad.error"/> says why when it fails.</returns>
    /// <exception cref="ArgumentOutOfRangeException"><paramref name="strategy"/> is not a strategy.</exception>
    public static AssetLoad<T> GetAssetAsync<T>(Guid uid, LoadStrategy strategy = LoadStrategy.All)
        where T : Asset<T>, new()
    {
        byte checkedStrategy = AssetLoad.CheckStrategy(strategy);
        T asset = GetAsset<T>(uid);
        return new AssetLoad<T>(internal_m2n_load_asset_async_uid(uid, typeof(T), checkedStrategy), strategy, asset);
    }

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern Guid internal_m2n_get_asset_by_uuid(Guid uid, Type obj);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern Guid internal_m2n_get_asset_by_key(string key, Type obj);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern uint internal_m2n_load_asset_async_uid(Guid uid, Type obj, byte strategy);
}

/// <summary>
/// Texture asset handle.
/// </summary>
public class Texture : Asset<Texture>
{
}

/// <summary>
/// What a camera writes into a <see cref="RenderTexture"/>.
/// </summary>
public enum RenderTextureImage : byte
{
    /// <summary>
    /// The camera's finished picture, as the screen would show it: a UI image shows it as it is, and a material reads
    /// it as light.
    /// </summary>
    Final = 0,
    /// <summary>
    /// The light the camera sees, before exposure, bloom, tone mapping and post-process materials: put it in a
    /// material's emissive for a monitor or a mirror, and the camera looking at it exposes and tone maps it once, with
    /// the rest of its scene. It holds no world-space UI or 3D text, which draw as display values. A UI image shows
    /// it unexposed.
    /// </summary>
    SceneLight = 1,
}

/// <summary>
/// A texture a camera renders into (<see cref="CameraComponent.targetTexture"/>), made by a script. A Render Texture
/// asset (.rtex) of the project does the same without a script; a field of type <see cref="Texture"/> takes either.
/// </summary>
public sealed class RenderTexture : Texture
{
    /// <summary>
    /// Makes a render texture of <paramref name="width"/> x <paramref name="height"/> pixels, within the largest
    /// texture the device makes, that holds the <see cref="RenderTextureImage.Final"/> image. It lives until
    /// <see cref="Release"/>, or until play mode ends.
    /// </summary>
    /// <returns>The texture; null when the device cannot make it.</returns>
    /// <exception cref="ArgumentException">The width or the height is less than 1.</exception>
    public static RenderTexture Create(int width, int height)
    {
        return Create(width, height, RenderTextureImage.Final);
    }

    /// <summary>
    /// Makes a render texture of <paramref name="width"/> x <paramref name="height"/> pixels, within the largest
    /// texture the device makes, that holds <paramref name="image"/>. It lives until <see cref="Release"/>, or until
    /// play mode ends.
    /// </summary>
    /// <returns>The texture; null when the device cannot make it.</returns>
    /// <exception cref="ArgumentException">The width or the height is less than 1, or the image is not one of
    /// <see cref="RenderTextureImage"/>.</exception>
    public static RenderTexture Create(int width, int height, RenderTextureImage image)
    {
        Guid uid = internal_m2n_render_texture_create(width, height, (byte)image);
        return uid == Guid.Empty ? null : new RenderTexture { uid = uid };
    }

    /// <summary>The texture's width in pixels; 0 once released.</summary>
    public int width => (int)internal_m2n_render_texture_get_size(uid).x;

    /// <summary>The texture's height in pixels; 0 once released.</summary>
    public int height => (int)internal_m2n_render_texture_get_size(uid).y;

    /// <summary>
    /// Releases the texture: a camera whose target it is renders nothing, and what reads it shows nothing.
    /// </summary>
    public void Release()
    {
        internal_m2n_render_texture_release(uid);
    }

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern Guid internal_m2n_render_texture_create(int width, int height, byte image);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern void internal_m2n_render_texture_release(Guid uid);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern Vector2 internal_m2n_render_texture_get_size(Guid uid);
}

/// <summary>
/// A property of a material, as the typed getters and setters of <see cref="Material"/> and
/// <see cref="MaterialInstance"/> (<see cref="Material.SetColor"/>, <see cref="Material.SetFloat"/>,
/// <see cref="Material.SetVector"/>, <see cref="Material.SetTexture"/>),
/// <see cref="MaterialInstance.IsOverridden"/> and <see cref="MaterialInstance.Revert"/> name it. Each is a
/// parameter or a texture of the Standard material graph ("Base Color", "Color Map"); setting one a graph does not have
/// changes nothing and logs a warning once per material.
/// The alpha and cull modes are the graph's and only read.
/// </summary>
public enum MaterialProperty
{
    /// <summary>Base (albedo) color. On the Standard material its alpha is the Opacity of a see-through Blend Mode
    /// (Dithered, Translucent), and an Opaque one fades by it where the camera sees it, its shadow staying whole; a
    /// masked one clips by it.</summary>
    BaseColor,
    /// <summary>Emissive color.</summary>
    EmissiveColor,
    /// <summary>Subsurface color; alpha is the subsurface opacity.</summary>
    SubsurfaceColor,
    /// <summary>Multiplier of the emissive color.</summary>
    EmissiveIntensity,
    /// <summary>Surface roughness; on a specular-workflow material it reads and writes Glossiness as 1 - roughness.
    /// </summary>
    Roughness,
    /// <summary>How metallic the surface is, 0 to 1. A specular-workflow material has none: setting it there changes
    /// nothing and logs a warning.</summary>
    Metallic,
    /// <summary>Normal-map bump intensity.</summary>
    Bumpiness,
    /// <summary>Alpha below which a masked surface is cut out.</summary>
    AlphaCutoff,
    /// <summary>UV tiling scale.</summary>
    Tiling,
    /// <summary>Base color texture.</summary>
    ColorMap,
    /// <summary>Normal map.</summary>
    NormalMap,
    /// <summary>Roughness texture.</summary>
    RoughnessMap,
    /// <summary>Metallic texture.</summary>
    MetallicMap,
    /// <summary>Emissive texture.</summary>
    EmissiveMap,
    /// <summary>Ambient occlusion texture.</summary>
    AoMap,
    /// <summary>How the material treats alpha: the graph's (masked, translucent or opaque); setting it does nothing.</summary>
    AlphaMode,
    /// <summary>Which faces the material hides: the graph's Two Sided and Cull Front Faces settings; setting it does
    /// nothing.</summary>
    CullMode,
}

/// <summary>
/// The value type of each <see cref="MaterialProperty"/>: the typed getters and setters of <see cref="Material"/> and
/// <see cref="MaterialInstance"/> reject a property that holds another type.
/// </summary>
internal static class MaterialPropertyTypes
{
    internal static void RequireColor(MaterialProperty property)
    {
        bool isColor = property == MaterialProperty.BaseColor ||
                       property == MaterialProperty.EmissiveColor ||
                       property == MaterialProperty.SubsurfaceColor;
        Require(isColor, property, "BaseColor, EmissiveColor or SubsurfaceColor");
    }

    internal static void RequireFloat(MaterialProperty property)
    {
        bool isFloat = property == MaterialProperty.EmissiveIntensity ||
                       property == MaterialProperty.Roughness ||
                       property == MaterialProperty.Metallic ||
                       property == MaterialProperty.Bumpiness ||
                       property == MaterialProperty.AlphaCutoff;
        Require(isFloat, property, "EmissiveIntensity, Roughness, Metallic, Bumpiness or AlphaCutoff");
    }

    internal static void RequireVector(MaterialProperty property)
    {
        Require(property == MaterialProperty.Tiling, property, "Tiling");
    }

    internal static void RequireTexture(MaterialProperty property)
    {
        bool isTexture = property == MaterialProperty.ColorMap ||
                         property == MaterialProperty.NormalMap ||
                         property == MaterialProperty.RoughnessMap ||
                         property == MaterialProperty.MetallicMap ||
                         property == MaterialProperty.EmissiveMap ||
                         property == MaterialProperty.AoMap;
        Require(isTexture, property, "ColorMap, NormalMap, RoughnessMap, MetallicMap, EmissiveMap or AoMap");
    }

    private static void Require(bool isOfType, MaterialProperty property, string expected)
    {
        if (!isOfType)
        {
            throw new ArgumentException($"{property} is not one of {expected}.", nameof(property));
        }
    }
}

/// <summary>
/// How a material treats alpha.
/// </summary>
public enum MaterialAlphaMode
{
    /// <summary>No alpha clip; casts solid shadows.</summary>
    Opaque,
    /// <summary>Hard cutoff at the alpha cutoff; casts cutout shadows.</summary>
    Mask,
    /// <summary>See-through (any <see cref="MaterialBlendMode"/> but Opaque); does not cast shadows.</summary>
    Blend,
}

/// <summary>
/// How a material's surface covers what is behind it: its graph's Blend Mode (C++ material_blend_mode).
/// </summary>
public enum MaterialBlendMode
{
    /// <summary>Covers what is behind it; an Opacity Mask cuts it out.</summary>
    Opaque,
    /// <summary>See-through by a dither of its Opacity, lit and shadowed like opaque surfaces.</summary>
    Dithered,
    /// <summary>Blended over the scene by its Opacity after the lighting: glass, water, fades.</summary>
    Translucent,
    /// <summary>Adds its colour as it is while its Opacity covers what is behind: light that also occludes.</summary>
    Premultiplied,
    /// <summary>Adds its light to the scene, scaled by its Opacity.</summary>
    Additive,
    /// <summary>Multiplies the scene behind it by its colour.</summary>
    Modulate,
}

/// <summary>
/// Which light a material's surface takes: its graph's Shading Model (C++ material_shading_model).
/// </summary>
public enum MaterialShadingModel
{
    /// <summary>Takes the scene's light.</summary>
    DefaultLit,
    /// <summary>Shows its Emissive alone.</summary>
    Unlit,
    /// <summary>Thin leaves and blades: light passes through them in their Subsurface Color.</summary>
    Foliage,
}

/// <summary>
/// Which triangle faces a material hides.
/// </summary>
public enum MaterialCullMode
{
    /// <summary>Both sides are drawn (double sided).</summary>
    None,
    /// <summary>Clockwise faces are hidden.</summary>
    Clockwise,
    /// <summary>Counter-clockwise faces are hidden (the default).</summary>
    CounterClockwise,
}

/// <summary>
/// A shared material: a material asset that renderers use.
/// </summary>
/// <remarks>
/// Setting a property changes every renderer that uses the material, except the values a renderer's
/// <see cref="MaterialInstance"/> overrides. To change one renderer only, use its material instance
/// (<see cref="ModelComponent.GetMaterialInstance"/>). In play mode, what a script changes on a shared material
/// lasts until play stops.
/// </remarks>
public class Material : Asset<Material>
{
    /// <summary>Base (albedo) color. On the Standard material its alpha is the Opacity of a see-through Blend Mode
    /// (Dithered, Translucent), and an Opaque one fades by it where the camera sees it, its shadow staying whole; a
    /// masked one clips by it.</summary>
    public Color baseColor
    {
        get => internal_m2n_material_get_color(uid, (int)MaterialProperty.BaseColor);
        set => internal_m2n_material_set_color(uid, (int)MaterialProperty.BaseColor, value);
    }

    /// <summary>Emissive color.</summary>
    public Color emissiveColor
    {
        get => internal_m2n_material_get_color(uid, (int)MaterialProperty.EmissiveColor);
        set => internal_m2n_material_set_color(uid, (int)MaterialProperty.EmissiveColor, value);
    }

    /// <summary>Subsurface color; alpha is the subsurface opacity.</summary>
    public Color subsurfaceColor
    {
        get => internal_m2n_material_get_color(uid, (int)MaterialProperty.SubsurfaceColor);
        set => internal_m2n_material_set_color(uid, (int)MaterialProperty.SubsurfaceColor, value);
    }

    /// <summary>Multiplier of the emissive color: emitted light = emissiveColor x emissiveIntensity.</summary>
    public float emissiveIntensity
    {
        get => internal_m2n_material_get_float(uid, (int)MaterialProperty.EmissiveIntensity);
        set => internal_m2n_material_set_float(uid, (int)MaterialProperty.EmissiveIntensity, value);
    }

    /// <summary>Surface roughness; on a specular-workflow material it reads and writes Glossiness as 1 - roughness.
    /// </summary>
    public float roughness
    {
        get => internal_m2n_material_get_float(uid, (int)MaterialProperty.Roughness);
        set => internal_m2n_material_set_float(uid, (int)MaterialProperty.Roughness, value);
    }

    /// <summary>How metallic the surface is, 0 to 1. A specular-workflow material has none: setting it there changes
    /// nothing and logs a warning.</summary>
    public float metallic
    {
        get => internal_m2n_material_get_float(uid, (int)MaterialProperty.Metallic);
        set => internal_m2n_material_set_float(uid, (int)MaterialProperty.Metallic, value);
    }

    /// <summary>Normal-map bump intensity.</summary>
    public float bumpiness
    {
        get => internal_m2n_material_get_float(uid, (int)MaterialProperty.Bumpiness);
        set => internal_m2n_material_set_float(uid, (int)MaterialProperty.Bumpiness, value);
    }

    /// <summary>Alpha below which a masked surface is cut out.</summary>
    public float alphaCutoff
    {
        get => internal_m2n_material_get_float(uid, (int)MaterialProperty.AlphaCutoff);
        set => internal_m2n_material_set_float(uid, (int)MaterialProperty.AlphaCutoff, value);
    }

    /// <summary>UV tiling scale.</summary>
    public Vector2 tiling
    {
        get => internal_m2n_material_get_vector(uid, (int)MaterialProperty.Tiling);
        set => internal_m2n_material_set_vector(uid, (int)MaterialProperty.Tiling, value);
    }

    /// <summary>Base color texture, or null for the engine's default map.</summary>
    public Texture colorMap
    {
        get => GetTexture(MaterialProperty.ColorMap);
        set => SetTexture(MaterialProperty.ColorMap, value);
    }

    /// <summary>Normal map, or null for the engine's default map.</summary>
    public Texture normalMap
    {
        get => GetTexture(MaterialProperty.NormalMap);
        set => SetTexture(MaterialProperty.NormalMap, value);
    }

    /// <summary>Roughness texture, or null for the engine's default map.</summary>
    public Texture roughnessMap
    {
        get => GetTexture(MaterialProperty.RoughnessMap);
        set => SetTexture(MaterialProperty.RoughnessMap, value);
    }

    /// <summary>Metallic texture, or null for the engine's default map.</summary>
    public Texture metallicMap
    {
        get => GetTexture(MaterialProperty.MetallicMap);
        set => SetTexture(MaterialProperty.MetallicMap, value);
    }

    /// <summary>Emissive texture, or null for the engine's default map.</summary>
    public Texture emissiveMap
    {
        get => GetTexture(MaterialProperty.EmissiveMap);
        set => SetTexture(MaterialProperty.EmissiveMap, value);
    }

    /// <summary>Ambient occlusion texture, or null for the engine's default map.</summary>
    public Texture aoMap
    {
        get => GetTexture(MaterialProperty.AoMap);
        set => SetTexture(MaterialProperty.AoMap, value);
    }

    /// <summary>How the material treats alpha: the graph's; setting it does nothing (a warning is logged).</summary>
    public MaterialAlphaMode alphaMode
    {
        get => (MaterialAlphaMode)internal_m2n_material_get_mode(uid, (int)MaterialProperty.AlphaMode);
        set => internal_m2n_material_set_mode(uid, (int)MaterialProperty.AlphaMode, (int)value);
    }

    /// <summary>How the material's surface covers what is behind it: its graph's Blend Mode. Read only: the Material
    /// Graph sets it.</summary>
    public MaterialBlendMode blendMode => (MaterialBlendMode)internal_m2n_material_get_blend_mode(uid);

    /// <summary>Whether particle emitters can draw the material on their sprites, trails and ribbons: its graph's
    /// Particle Use, with a Blend Mode of the translucency pass. Read only: the Material Graph sets it.</summary>
    public bool particleUse => internal_m2n_material_get_particle_use(uid);

    /// <summary>Which light the material's surface takes: its graph's Shading Model. Read only: the Material Graph sets
    /// it.</summary>
    public MaterialShadingModel shadingModel => (MaterialShadingModel)internal_m2n_material_get_shading_model(uid);

    /// <summary>Which faces the material hides (None draws both sides): the graph's Two Sided and Cull Front Faces
    /// settings; setting it does nothing (a warning is logged).</summary>
    public MaterialCullMode cullMode
    {
        get => (MaterialCullMode)internal_m2n_material_get_mode(uid, (int)MaterialProperty.CullMode);
        set => internal_m2n_material_set_mode(uid, (int)MaterialProperty.CullMode, (int)value);
    }

    /// <summary>Gets a color property: BaseColor, EmissiveColor or SubsurfaceColor.</summary>
    /// <exception cref="ArgumentException"><paramref name="property"/> is not a color property.</exception>
    public Color GetColor(MaterialProperty property)
    {
        MaterialPropertyTypes.RequireColor(property);
        return internal_m2n_material_get_color(uid, (int)property);
    }

    /// <summary>
    /// Sets a color property for every renderer that uses the material: BaseColor, EmissiveColor or SubsurfaceColor.
    /// </summary>
    /// <exception cref="ArgumentException"><paramref name="property"/> is not a color property.</exception>
    public void SetColor(MaterialProperty property, Color value)
    {
        MaterialPropertyTypes.RequireColor(property);
        internal_m2n_material_set_color(uid, (int)property, value);
    }

    /// <summary>Gets a number property: EmissiveIntensity, Roughness, Metallic, Bumpiness or AlphaCutoff.</summary>
    /// <exception cref="ArgumentException"><paramref name="property"/> is not a number property.</exception>
    public float GetFloat(MaterialProperty property)
    {
        MaterialPropertyTypes.RequireFloat(property);
        return internal_m2n_material_get_float(uid, (int)property);
    }

    /// <summary>
    /// Sets a number property for every renderer that uses the material: EmissiveIntensity, Roughness, Metallic,
    /// Bumpiness or AlphaCutoff.
    /// </summary>
    /// <exception cref="ArgumentException"><paramref name="property"/> is not a number property.</exception>
    public void SetFloat(MaterialProperty property, float value)
    {
        MaterialPropertyTypes.RequireFloat(property);
        internal_m2n_material_set_float(uid, (int)property, value);
    }

    /// <summary>Gets a vector property: Tiling.</summary>
    /// <exception cref="ArgumentException"><paramref name="property"/> is not a vector property.</exception>
    public Vector2 GetVector(MaterialProperty property)
    {
        MaterialPropertyTypes.RequireVector(property);
        return internal_m2n_material_get_vector(uid, (int)property);
    }

    /// <summary>Sets a vector property for every renderer that uses the material: Tiling.</summary>
    /// <exception cref="ArgumentException"><paramref name="property"/> is not a vector property.</exception>
    public void SetVector(MaterialProperty property, Vector2 value)
    {
        MaterialPropertyTypes.RequireVector(property);
        internal_m2n_material_set_vector(uid, (int)property, value);
    }

    /// <summary>
    /// Gets a texture property: ColorMap, NormalMap, RoughnessMap, MetallicMap, EmissiveMap or AoMap.
    /// </summary>
    /// <returns>The texture, or null when the material uses the engine's default map.</returns>
    /// <exception cref="ArgumentException"><paramref name="property"/> is not a texture property.</exception>
    public Texture GetTexture(MaterialProperty property)
    {
        MaterialPropertyTypes.RequireTexture(property);
        var texture = internal_m2n_material_get_texture(uid, (int)property);
        return texture == Guid.Empty ? null : new Texture { uid = texture };
    }

    /// <summary>
    /// Sets a texture property for every renderer that uses the material: ColorMap, NormalMap, RoughnessMap,
    /// MetallicMap, EmissiveMap or AoMap.
    /// </summary>
    /// <param name="property">The texture property.</param>
    /// <param name="texture">The texture, or null for the engine's default map.</param>
    /// <exception cref="ArgumentException"><paramref name="property"/> is not a texture property.</exception>
    public void SetTexture(MaterialProperty property, Texture texture)
    {
        MaterialPropertyTypes.RequireTexture(property);
        internal_m2n_material_set_texture(uid, (int)property, texture?.uid ?? Guid.Empty);
    }

    /// <summary>Whether the material is a material graph with a parameter named <paramref name="name"/>.</summary>
    public bool HasParameter(string name)
    {
        return internal_m2n_material_has_parameter(uid, name);
    }

    /// <summary>Gets the number a material graph's Scalar Parameter takes.</summary>
    /// <exception cref="ArgumentException">The material has no parameter named <paramref name="name"/>.</exception>
    public float GetFloat(string name)
    {
        return GetVector(name).x;
    }

    /// <summary>
    /// Sets a material graph's Scalar Parameter for every renderer that uses the material; restored when play stops.
    /// </summary>
    /// <exception cref="ArgumentException">The material has no parameter named <paramref name="name"/>.</exception>
    public void SetFloat(string name, float value)
    {
        SetVector(name, new Vector4(value, 0.0f, 0.0f, 0.0f));
    }

    /// <summary>Gets the vector a material graph's Vector or Color Parameter takes.</summary>
    /// <exception cref="ArgumentException">The material has no parameter named <paramref name="name"/>.</exception>
    public Vector4 GetVector(string name)
    {
        if (!HasParameter(name))
        {
            throw new ArgumentException($"The material is not a material graph with a parameter named '{name}'.", nameof(name));
        }
        return internal_m2n_material_get_parameter(uid, name);
    }

    /// <summary>
    /// Sets a material graph's Vector or Color Parameter for every renderer that uses the material; restored when play
    /// stops.
    /// </summary>
    /// <exception cref="ArgumentException">The material has no parameter named <paramref name="name"/>.</exception>
    public void SetVector(string name, Vector4 value)
    {
        if (!internal_m2n_material_set_parameter(uid, name, value))
        {
            throw new ArgumentException($"The material is not a material graph with a parameter named '{name}'.", nameof(name));
        }
    }

    /// <summary>Gets the color a material graph's Color Parameter takes.</summary>
    /// <exception cref="ArgumentException">The material has no parameter named <paramref name="name"/>.</exception>
    public Color GetColor(string name)
    {
        var value = GetVector(name);
        return new Color(value.x, value.y, value.z, value.w);
    }

    /// <summary>
    /// Sets a material graph's Color Parameter for every renderer that uses the material; restored when play stops.
    /// </summary>
    /// <exception cref="ArgumentException">The material has no parameter named <paramref name="name"/>.</exception>
    public void SetColor(string name, Color value)
    {
        SetVector(name, new Vector4(value.r, value.g, value.b, value.a));
    }

    /// <summary>Gets the texture a material graph's texture node, named by its id, samples.</summary>
    /// <returns>The texture, or null when the node samples the engine's default texture.</returns>
    /// <exception cref="ArgumentException">The material has no texture node <paramref name="textureNode"/>.</exception>
    public Texture GetTexture(string textureNode)
    {
        if (!internal_m2n_material_has_texture_node(uid, textureNode))
        {
            throw new ArgumentException($"The material is not a material graph with a texture node '{textureNode}'.", nameof(textureNode));
        }
        var texture = internal_m2n_material_get_texture_by_name(uid, textureNode);
        return texture == Guid.Empty ? null : new Texture { uid = texture };
    }

    /// <summary>
    /// Sets the texture of a material graph's texture node, named by its id, for every renderer that uses the material;
    /// restored when play stops.
    /// </summary>
    /// <param name="textureNode">The texture node's id.</param>
    /// <param name="texture">The texture, or null for the engine's default texture.</param>
    /// <exception cref="ArgumentException">The material has no texture node <paramref name="textureNode"/>.</exception>
    public void SetTexture(string textureNode, Texture texture)
    {
        if (!internal_m2n_material_set_texture_by_name(uid, textureNode, texture?.uid ?? Guid.Empty))
        {
            throw new ArgumentException($"The material is not a material graph with a texture node '{textureNode}'.", nameof(textureNode));
        }
    }

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern bool internal_m2n_material_has_parameter(Guid uid, string name);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern Vector4 internal_m2n_material_get_parameter(Guid uid, string name);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern bool internal_m2n_material_set_parameter(Guid uid, string name, Vector4 value);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern bool internal_m2n_material_has_texture_node(Guid uid, string name);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern Guid internal_m2n_material_get_texture_by_name(Guid uid, string name);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern bool internal_m2n_material_set_texture_by_name(Guid uid, string name, Guid texture);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern void internal_m2n_material_set_color(Guid uid, int property, Color value);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern Color internal_m2n_material_get_color(Guid uid, int property);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern void internal_m2n_material_set_float(Guid uid, int property, float value);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern float internal_m2n_material_get_float(Guid uid, int property);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern void internal_m2n_material_set_vector(Guid uid, int property, Vector2 value);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern Vector2 internal_m2n_material_get_vector(Guid uid, int property);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern void internal_m2n_material_set_texture(Guid uid, int property, Guid texture);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern Guid internal_m2n_material_get_texture(Guid uid, int property);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern void internal_m2n_material_set_mode(Guid uid, int property, int value);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern int internal_m2n_material_get_mode(Guid uid, int property);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern int internal_m2n_material_get_blend_mode(Guid uid);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern bool internal_m2n_material_get_particle_use(Guid uid);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern int internal_m2n_material_get_shading_model(Guid uid);
}

/// <summary>
/// Mesh asset handle.
/// </summary>
public class Mesh : Asset<Mesh>
{
}

/// <summary>
/// Animation clip asset handle.
/// </summary>
public class AnimationClip : Asset<AnimationClip>
{
    /// <summary>
    /// Gets the length of the animation clip in seconds.
    /// </summary>
    public float length
    {
        get
        {
            return internal_m2n_animation_clip_get_length(uid);
        }
    }

    /// <summary>
    /// Gets the name of the animation clip.
    /// </summary>
    public string name
    {
        get
        {
            return internal_m2n_animation_clip_get_name(uid);
        }
    }

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern float internal_m2n_animation_clip_get_length(Guid uid);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern string internal_m2n_animation_clip_get_name(Guid uid);
}

/// <summary>
/// Animation controller asset handle: a state machine of animation states, transitions and
/// parameters. Assign it to <see cref="AnimationComponent.controller"/> and drive it with
/// <see cref="AnimationComponent.SetFloat"/>, <see cref="AnimationComponent.SetTrigger"/> and friends.
/// </summary>
public class AnimationController : Asset<AnimationController>
{
}

/// <summary>
/// Physics material asset handle.
/// </summary>
public class PhysicsMaterial : Asset<PhysicsMaterial>
{
    /// <summary>
    /// How much a destructible of this material takes before its pieces come apart: newton seconds of impulse per
    /// square meter of the face between two pieces. Damage wears it down and it never grows back, so repeated small hits
    /// crack a wall and then break it. Reading it loads the material; one that did not load reads the default, 1000.
    /// </summary>
    public float fractureStrength => internal_m2n_physics_material_get_fracture_strength(uid);

    /// <summary>
    /// How much weight a destructible of this material carries across the face between two pieces, in pascals (newtons
    /// per square meter), before that face breaks and the part it holds falls; 0 carries any weight. Reading it loads
    /// the material; one that did not load reads the default, 0.
    /// </summary>
    public float loadStrength => internal_m2n_physics_material_get_load_strength(uid);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern float internal_m2n_physics_material_get_fracture_strength(Guid uid);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern float internal_m2n_physics_material_get_load_strength(Guid uid);
}

/// <summary>
/// Destructible asset handle: a model cut into pieces, which a <see cref="DestructibleComponent"/> breaks the model
/// on its entity into.
/// </summary>
public class Destructible : Asset<Destructible>
{
}

/// <summary>
/// UI visual-tree (RML/layout) asset handle.
/// </summary>
public class VisualTree : Asset<VisualTree>
{
}

/// <summary>
/// UI stylesheet asset handle.
/// </summary>
public class StyleSheet : Asset<StyleSheet>
{
}

/// <summary>
/// Font asset handle.
/// </summary>
public class Font : Asset<Font>
{
}

/// <summary>
/// Audio clip asset handle.
/// </summary>
public class AudioClip : Asset<AudioClip>
{
    /// <summary>
    /// Gets the length of the audio clip in seconds.
    /// </summary>
    public float length
    {
        get
        {
            return internal_m2n_audio_clip_get_length(uid);
        }
    }

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern float internal_m2n_audio_clip_get_length(Guid uid);
}

/// <summary>
/// Video clip asset handle: a video a <see cref="VideoPlayerComponent"/> plays. Reading its length or size loads the
/// clip's description and table of pictures; the pictures stay in their file until a player plays them.
/// </summary>
public class VideoClip : Asset<VideoClip>
{
    /// <summary>
    /// The length of the video clip in seconds; 0 for a clip that did not load.
    /// </summary>
    public double length => internal_m2n_video_clip_get_length(uid);

    /// <summary>
    /// The width of the video's pictures in pixels; 0 for a clip that did not load.
    /// </summary>
    public int width => internal_m2n_video_clip_get_width(uid);

    /// <summary>
    /// The height of the video's pictures in pixels; 0 for a clip that did not load.
    /// </summary>
    public int height => internal_m2n_video_clip_get_height(uid);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern double internal_m2n_video_clip_get_length(Guid uid);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern int internal_m2n_video_clip_get_width(Guid uid);

    [MethodImpl(MethodImplOptions.InternalCall)]
    private static extern int internal_m2n_video_clip_get_height(Guid uid);
}

}
