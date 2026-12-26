using System;
using System.Runtime.CompilerServices;

namespace Unravel.Core
{
    /// <summary>
    /// Represents a scene in the application, providing methods to manage entities and load or destroy scenes.
    /// </summary>
    public class Scene : Asset<Scene>
    {
        /// <summary>
        /// Switches to a scene by its key. The file starts reading at once, and the switch happens on the next
        /// script update, behind any scene load or unload called before it; a file still being read then is waited
        /// for.
        /// </summary>
        /// <remarks>
        /// When several switches are asked for before that update, only the last one happens. The scenes it replaces
        /// are not loaded, so none of their scripts run and nothing in them can stay with
        /// <see cref="DontDestroyOnLoad"/>; to bring entities that stay, add their scene with
        /// <see cref="LoadSceneAdditive(string, LoadStrategy)"/>. A scene that cannot be loaded replaces nothing.
        /// </remarks>
        /// <param name="key">The key identifying the scene to load.</param>
        /// <param name="strategy">What loads before the switch. <see cref="LoadStrategy.File"/> reads the
        /// file only, and each asset loads when the scene first uses it.</param>
        /// <exception cref="ArgumentOutOfRangeException"><paramref name="strategy"/> is not a strategy.</exception>
        public static void LoadScene(string key, LoadStrategy strategy = LoadStrategy.File)
        {
            internal_m2n_load_scene(key, AssetLoad.CheckStrategy(strategy));
        }

        /// <summary>
        /// Switches to a Scene asset. See <see cref="LoadScene(string, LoadStrategy)"/>.
        /// </summary>
        /// <param name="scene">The Scene asset to load.</param>
        /// <param name="strategy">What loads before the switch.</param>
        /// <exception cref="ArgumentOutOfRangeException"><paramref name="strategy"/> is not a strategy.</exception>
        public static void LoadScene(Scene scene, LoadStrategy strategy = LoadStrategy.File)
        {
            internal_m2n_load_scene_uid(scene.uid, AssetLoad.CheckStrategy(strategy));
        }

        /// <summary>
        /// Starts loading a scene by its key and returns at once, without switching to it or adding it. Read the
        /// load's <see cref="AssetLoad.progress"/>, or await <see cref="AssetLoad.WaitAsync"/>, then call
        /// <see cref="SceneLoad.Switch"/> or <see cref="SceneLoad.Add"/>. The load lasts until it is loaded,
        /// <see cref="AssetLoad.Cancel"/> is called or play stops, whatever happens to the script that started it;
        /// a ready load holds the assets it loaded until then.
        /// </summary>
        /// <param name="key">The key identifying the scene to load.</param>
        /// <param name="strategy">What loads before the load is done. <see cref="LoadStrategy.All"/> loads
        /// every asset the scene names and what those name in turn, so the switch waits for none.</param>
        /// <returns>The load.</returns>
        /// <exception cref="ArgumentOutOfRangeException"><paramref name="strategy"/> is not a strategy.</exception>
        /// <example><code>
        /// var load = Scene.LoadSceneAsync("app:/data/levels/level2.spfb");
        /// while (!load.isDone)
        /// {
        ///     Log.Info($"Loading: {load.progress:P0}");
        ///     await Awaitable.NextFrameAsync(destroyCancellationToken);
        /// }
        /// load.Switch();
        /// </code></example>
        public static SceneLoad LoadSceneAsync(string key, LoadStrategy strategy = LoadStrategy.All)
        {
            byte checkedStrategy = AssetLoad.CheckStrategy(strategy);
            // The load starts from the id GetAsset resolved the key to, so a key with no scene is reported once.
            Scene scene = Assets.GetAsset<Scene>(key);
            return new SceneLoad(internal_m2n_load_scene_async_uid(scene.uid, checkedStrategy), strategy, scene);
        }

        /// <summary>
        /// Starts loading a Scene asset and returns at once. See <see cref="LoadSceneAsync(string, LoadStrategy)"/>.
        /// </summary>
        /// <param name="scene">The Scene asset to load.</param>
        /// <param name="strategy">What loads before the load is done.</param>
        /// <returns>The load.</returns>
        /// <exception cref="ArgumentOutOfRangeException"><paramref name="strategy"/> is not a strategy.</exception>
        public static SceneLoad LoadSceneAsync(Scene scene, LoadStrategy strategy = LoadStrategy.All)
        {
            byte checkedStrategy = AssetLoad.CheckStrategy(strategy);
            return new SceneLoad(internal_m2n_load_scene_async_uid(scene.uid, checkedStrategy), strategy, scene);
        }

        /// <summary>
        /// Reloads the current scene from its source prefab asset, at the same point
        /// <see cref="LoadScene(string, LoadStrategy)"/> would switch. Called more than once before that point, it
        /// reloads the scene once. After a switch that has not happened yet, that switch's scene loads, once.
        /// </summary>
        public static void ReloadScene()
        {
            internal_m2n_reload_scene();
        }

        /// <summary>
        /// Loads a scene next to the current one, at the same point <see cref="LoadScene(string, LoadStrategy)"/> would,
        /// so calls apply in the order they were made. Its entities stay until
        /// <see cref="UnloadScene(SceneInstance)"/>, <see cref="LoadScene(string, LoadStrategy)"/> or <see cref="ReloadScene"/>
        /// removes them. Entities its scripts create while it starts belong to it; entities created later
        /// belong to it only when they are parented under one of its entities.
        /// </summary>
        /// <param name="key">The key identifying the scene to load.</param>
        /// <param name="strategy">What loads before the scene is added. <see cref="LoadStrategy.File"/>
        /// reads the file only, and each asset loads when the scene first uses it.</param>
        /// <returns>The loaded scene, for <see cref="UnloadScene(SceneInstance)"/>.</returns>
        /// <exception cref="ArgumentOutOfRangeException"><paramref name="strategy"/> is not a strategy.</exception>
        public static SceneInstance LoadSceneAdditive(string key, LoadStrategy strategy = LoadStrategy.File)
        {
            return new SceneInstance(internal_m2n_load_scene_additive(key, AssetLoad.CheckStrategy(strategy)));
        }

        /// <summary>
        /// Loads a Scene asset next to the current one. See <see cref="LoadSceneAdditive(string, LoadStrategy)"/>.
        /// </summary>
        /// <param name="scene">The Scene asset to load.</param>
        /// <param name="strategy">What loads before the scene is added.</param>
        /// <returns>The loaded scene, for <see cref="UnloadScene(SceneInstance)"/>.</returns>
        /// <exception cref="ArgumentOutOfRangeException"><paramref name="strategy"/> is not a strategy.</exception>
        public static SceneInstance LoadSceneAdditive(Scene scene, LoadStrategy strategy = LoadStrategy.File)
        {
            return new SceneInstance(internal_m2n_load_scene_additive_uid(scene.uid, AssetLoad.CheckStrategy(strategy)));
        }

        /// <summary>
        /// Removes the entities of a scene loaded with <see cref="LoadSceneAdditive(string, LoadStrategy)"/>, with
        /// everything parented under them, at the same point <see cref="DestroyEntity"/> would.
        /// Entities made persistent with <see cref="DontDestroyOnLoad"/> stay.
        /// </summary>
        /// <param name="instance">The scene to unload.</param>
        public static void UnloadScene(SceneInstance instance)
        {
            internal_m2n_unload_scene(instance.Group);
        }

        /// <summary>
        /// Keeps a root entity, with everything parented under it, through <see cref="LoadScene(string, LoadStrategy)"/>,
        /// <see cref="ReloadScene"/> and <see cref="UnloadScene(SceneInstance)"/>.
        /// </summary>
        /// <param name="entity">The entity to keep. It must have no parent.</param>
        /// <returns><c>true</c> if the entity is kept; <c>false</c> if it has a parent.</returns>
        public static bool DontDestroyOnLoad(Entity entity)
        {
            return internal_m2n_dont_destroy_on_load(entity);
        }

        /// <summary>
        /// Instantiates an entity from a specified prefab.
        /// </summary>
        /// <param name="prefab">The prefab to instantiate.</param>
        /// <returns>The instantiated entity.</returns>
        public static Entity Instantiate(Prefab prefab)
        {
            return internal_m2n_create_entity_from_prefab_uid(prefab.uid);
        }

        /// <summary>
        /// Instantiates an entity from a prefab identified by a key.
        /// </summary>
        /// <param name="key">The key identifying the prefab to instantiate.</param>
        /// <returns>The instantiated entity.</returns>
        public static Entity Instantiate(string key)
        {
            return internal_m2n_create_entity_from_prefab_key(key);
        }

        /// <summary>
        /// Instantiates an entity from a specified prefab with a parent entity.
        /// </summary>
        /// <param name="prefab">The prefab to instantiate.</param>
        /// <param name="parent">The parent entity to attach the instantiated entity to.</param>
        /// <returns>The instantiated entity.</returns>
        public static Entity Instantiate(Prefab prefab, Entity parent)
        {
            return internal_m2n_create_entity_from_prefab_uid_with_parent(prefab.uid, parent);
        }

        /// <summary>
        /// Instantiates an entity from a prefab identified by a key with a parent entity.
        /// </summary>
        /// <param name="key">The key identifying the prefab to instantiate.</param>
        /// <param name="parent">The parent entity to attach the instantiated entity to.</param>
        /// <returns>The instantiated entity.</returns>
        public static Entity Instantiate(string key, Entity parent)
        {
            return internal_m2n_create_entity_from_prefab_key_with_parent(key, parent);
        }

        /// <summary>
        /// Instantiates an entity from a specified prefab at a specific position.
        /// </summary>
        /// <param name="prefab">The prefab to instantiate.</param>
        /// <param name="position">The world position where the entity will be instantiated.</param>
        /// <returns>The instantiated entity.</returns>
        public static Entity Instantiate(Prefab prefab, Vector3 position)
        {
            return internal_m2n_create_entity_from_prefab_uid_with_position(prefab.uid, position);
        }

        /// <summary>
        /// Instantiates an entity from a prefab identified by a key at a specific position.
        /// </summary>
        /// <param name="key">The key identifying the prefab to instantiate.</param>
        /// <param name="position">The world position where the entity will be instantiated.</param>
        /// <returns>The instantiated entity.</returns>
        public static Entity Instantiate(string key, Vector3 position)
        {
            return internal_m2n_create_entity_from_prefab_key_with_position(key, position);
        }

        /// <summary>
        /// Instantiates an entity from a specified prefab at a specific position with a parent entity.
        /// </summary>
        /// <param name="prefab">The prefab to instantiate.</param>
        /// <param name="position">The world position where the entity will be instantiated.</param>
        /// <param name="parent">The parent entity to attach the instantiated entity to.</param>
        /// <returns>The instantiated entity.</returns>
        public static Entity Instantiate(Prefab prefab, Vector3 position, Entity parent)
        {
            return internal_m2n_create_entity_from_prefab_uid_with_position_parent(prefab.uid, position, parent);
        }

        /// <summary>
        /// Instantiates an entity from a prefab identified by a key at a specific position with a parent entity.
        /// </summary>
        /// <param name="key">The key identifying the prefab to instantiate.</param>
        /// <param name="position">The world position where the entity will be instantiated.</param>
        /// <param name="parent">The parent entity to attach the instantiated entity to.</param>
        /// <returns>The instantiated entity.</returns>
        public static Entity Instantiate(string key, Vector3 position, Entity parent)
        {
            return internal_m2n_create_entity_from_prefab_key_with_position_parent(key, position, parent);
        }

        /// <summary>
        /// Instantiates an entity from a specified prefab at a specific position and rotation with a parent entity.
        /// </summary>
        /// <param name="prefab">The prefab to instantiate.</param>
        /// <param name="position">The world position where the entity will be instantiated.</param>
        /// <param name="rotation">The world rotation of the entity.</param>
        /// <param name="parent">The parent entity to attach the instantiated entity to.</param>
        /// <returns>The instantiated entity.</returns>
        public static Entity Instantiate(Prefab prefab, Vector3 position, Quaternion rotation, Entity parent)
        {
            return internal_m2n_create_entity_from_prefab_uid_with_position_rotation_parent(prefab.uid, position, rotation, parent);
        }

        /// <summary>
        /// Instantiates an entity from a prefab identified by a key at a specific position and rotation with a parent entity.
        /// </summary>
        /// <param name="key">The key identifying the prefab to instantiate.</param>
        /// <param name="position">The world position where the entity will be instantiated.</param>
        /// <param name="rotation">The world rotation of the entity.</param>
        /// <param name="parent">The parent entity to attach the instantiated entity to.</param>
        /// <returns>The instantiated entity.</returns>
        public static Entity Instantiate(string key, Vector3 position, Quaternion rotation, Entity parent)
        {
            return internal_m2n_create_entity_from_prefab_key_with_position_rotation_parent(key, position, rotation, parent);
        }

        /// <summary>
        /// Clones an existing entity.
        /// </summary>
        /// <param name="e">The entity to clone.</param>
        /// <returns>A new entity that is a clone of the specified entity.</returns>
        public static Entity CloneEntity(Entity e)
        {
            return internal_m2n_clone_entity(e);
        }

        /// <summary>
        /// Creates a new entity with the specified name.
        /// </summary>
        /// <param name="name">The name to assign to the new entity. Defaults to "Unnamed".</param>
        /// <returns>The newly created entity.</returns>
        public static Entity CreateEntity(string name = "Unnamed")
        {
            return internal_m2n_create_entity(name);
        }

        /// <summary>
        /// Destroys the specified entity after a delay.
        /// </summary>
        /// <param name="entity">The entity to destroy.</param>
        /// <param name="seconds">The delay in seconds before destruction. Defaults to 0.</param>
        public static void DestroyEntity(Entity entity, float seconds = 0.0f)
        {
            unsafe
            {
                internal_m2n_destroy_entity(entity, seconds);
            }
        }

        /// <summary>
        /// Immediately destroys the specified entity.
        /// </summary>
        /// <param name="entity">The entity to destroy.</param>
        public static void DestroyEntityImmediate(Entity entity)
        {
            unsafe
            {
                internal_m2n_destroy_entity_immediate(entity);
            }
        }

        /// <summary>
        /// Determines whether the specified entity is valid within the current scene.
        /// </summary>
        /// <param name="entity">The entity to validate.</param>
        /// <returns><c>true</c> if the entity is valid; otherwise, <c>false</c>.</returns>
        public static bool IsEntityValid(Entity entity)
        {
            return internal_m2n_is_entity_valid(entity);
        }

        /// <summary>
        /// Finds the first entity with the specified tag.
        /// </summary>
        /// <param name="tag">The tag to search for.</param>
        /// <returns>The entity with the specified tag, or <c>invalid</c> if no such entity exists.</returns>
        public static Entity FindEntityByTag(string tag)
        {
            return internal_m2n_find_entity_by_tag(tag);
        }

        /// <summary>
        /// Finds all entities with the specified tag.
        /// </summary>
        /// <param name="tag">The tag to search for.</param>
        /// <returns>The entities with the specified tag, or <c>empty</c> if no entities match.</returns>
        public static Entity[] FindEntitiesByTag(string tag)
        {

            byte[] rawEntities = internal_m2n_find_entities_by_tag(tag);
            return rawEntities.ToStructArray<Entity>();
        }

        
        /// <summary>
        /// Finds the first entity with the specified name.
        /// </summary>
        /// <param name="name">The name to search for.</param>
        /// <returns>The entity with the specified name, or <c>invalid</c> if no such entity exists.</returns>
        public static Entity FindEntityByName(string name)
        {
            return internal_m2n_find_entity_by_name(name);
        }


        /// <summary>
        /// Finds all entities with the specified name.
        /// </summary>
        /// <param name="name">The name to search for.</param>
        /// <returns>The entities with the specified name, or <c>empty</c> if no entities match.</returns>
        public static Entity[] FindEntitiesByName(string name)
        {

            byte[] rawEntities = internal_m2n_find_entities_by_name(name);
            return rawEntities.ToStructArray<Entity>();
        }

        /// <summary>
        /// Finds all entities that have the specified component type.
        /// </summary>
        /// <typeparam name="T">The component type to search for.</typeparam>
        /// <returns>The entities that have the specified component, or empty if no entities match.</returns>
        public static Entity[] FindEntitiesWithComponent<T>() where T : Component
        {
            byte[] rawEntities = internal_m2n_find_entities_with_component(typeof(T));
            return rawEntities.ToStructArray<Entity>();
        }

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_load_scene(string key, byte strategy);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_load_scene_uid(Guid uid, byte strategy);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern uint internal_m2n_load_scene_async_uid(Guid uid, byte strategy);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_reload_scene();

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern uint internal_m2n_load_scene_additive(string key, byte strategy);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern uint internal_m2n_load_scene_additive_uid(Guid uid, byte strategy);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern void internal_m2n_unload_scene(uint group);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_dont_destroy_on_load(Entity entity);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private extern void internal_m2n_create_scene();

        [MethodImpl(MethodImplOptions.InternalCall)]
        private extern void internal_m2n_destroy_scene();

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_create_entity_from_prefab_uid(Guid uid);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_create_entity_from_prefab_key(string key);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_create_entity_from_prefab_uid_with_parent(Guid uid, Entity parent);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_create_entity_from_prefab_key_with_parent(string key, Entity parent);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_create_entity_from_prefab_uid_with_position(Guid uid, Vector3 position);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_create_entity_from_prefab_key_with_position(string key, Vector3 position);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_create_entity_from_prefab_uid_with_position_parent(Guid uid, Vector3 position, Entity parent);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_create_entity_from_prefab_key_with_position_parent(string key, Vector3 position, Entity parent);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_create_entity_from_prefab_uid_with_position_rotation_parent(Guid uid, Vector3 position, Quaternion rotation, Entity parent);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_create_entity_from_prefab_key_with_position_rotation_parent(string key, Vector3 position, Quaternion rotation, Entity parent);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_create_entity(string name);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_clone_entity(Entity id);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_destroy_entity(Entity id, float seconds);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_destroy_entity_immediate(Entity id);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern bool internal_m2n_is_entity_valid(Entity id);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_find_entity_by_name(string name);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern byte[] internal_m2n_find_entities_by_name(string name);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern Entity internal_m2n_find_entity_by_tag(string tag);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern byte[] internal_m2n_find_entities_by_tag(string tag);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern byte[] internal_m2n_find_entities_with_component(Type componentType);

        [MethodImpl(MethodImplOptions.InternalCall)]
        private static extern byte[] internal_m2n_find_entities_with_components(Type[] componentTypes);
    }

    /// <summary>
    /// A scene loaded next to the current one with <see cref="Scene.LoadSceneAdditive(string, LoadStrategy)"/>.
    /// </summary>
    public readonly struct SceneInstance
    {
        internal SceneInstance(uint group)
        {
            Group = group;
        }

        internal uint Group { get; }

        /// <summary>
        /// Whether this came from <see cref="Scene.LoadSceneAdditive(string, LoadStrategy)"/>. A default value is not valid.
        /// </summary>
        public bool IsValid => Group != 0;
    }
}
