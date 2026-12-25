using System;
using System.Collections;
using System.Globalization;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Reflection;
using System.Text;
using System.Threading;

namespace Unravel.Core
{

    /// <summary>
    /// Records the source file path of a script class for the authoring tools. Optional: the
    /// tools find a script's file from the library's debug symbols, or from a script named after
    /// the class; this attribute takes precedence over both.
    /// </summary>
    [AttributeUsage(AttributeTargets.Class, Inherited = false, AllowMultiple = false)]
    public sealed class ScriptSourceFileAttribute : Attribute
    {
        /// <summary>
        /// Absolute or compiler-provided path to the script source file.
        /// </summary>
        public string Path { get; }

        /// <summary>
        /// Creates the attribute, capturing the caller source path by default.
        /// </summary>
        /// <param name="path">Source file path; filled by the compiler when omitted.</param>
        public ScriptSourceFileAttribute([CallerFilePath] string path = "") => Path = path;
    }
    /// <summary>
    /// Represents a script component that provides lifecycle hooks and event handling for an entity.
    /// </summary>
    /// <remarks>
    /// Async code a script runs comes back to it on the script thread after each <c>await</c> (see
    /// <see cref="Awaitable"/>). When the script is destroyed or play stops, its pending awaits end
    /// cancelled at once (see <see cref="destroyCancellationToken"/>), and nothing else of its async
    /// work resumes. Never block on async code with <c>.Result</c>, <c>.Wait()</c> or
    /// <c>GetAwaiter().GetResult()</c>: the script thread would wait for itself and the game would
    /// freeze. Await it instead.
    /// </remarks>
    public abstract class ScriptComponent : Component
    {
        /// <summary>Levels of nested objects and entries of a list a tool sees in an invoked method's result.</summary>
        private const int InvokeResultDepth = 2;
        private const int InvokeResultItems = 32;

        private bool m_started = false;

        /// <summary>
        /// Determines whether this script is on a living entity.
        /// </summary>
        /// <returns><c>true</c> until the script is removed from its entity or the entity is destroyed.</returns>
        public override bool IsValid()
        {
            // A script that is removed loses its owner.
            return owner.IsValid();
        }

        [ThreadStatic]
        private static ScriptComponent t_running;

        /// <summary>A warning <see cref="WarnField"/> gave a member.</summary>
        private readonly struct FieldWarning
        {
            public readonly string field;
            public readonly string message;

            public FieldWarning(string field, string message)
            {
                this.field = field;
                this.message = message;
            }
        }

        /// <summary>The warnings of the <see cref="OnValidate"/> run on this thread, and the script it runs on.</summary>
        [ThreadStatic]
        private static System.Collections.Generic.List<FieldWarning> t_fieldWarnings;
        [ThreadStatic]
        private static ScriptComponent t_validated;

        /// <summary>
        /// The script whose code runs now on this thread (a lifecycle call, an update, a coroutine
        /// step, a UI callback), or null; worker threads a script starts have none. What it subscribes
        /// to is released when it is destroyed.
        /// </summary>
        internal static ScriptComponent running
        {
            get => t_running;
            private set => t_running = value;
        }

        /// <summary>
        /// Makes @p script the running script until the returned scope is disposed.
        /// </summary>
        internal static RunningScope Run(ScriptComponent script)
        {
            return new RunningScope(script);
        }

        /// <summary>
        /// Restores the previously running script, and its synchronization context, when disposed;
        /// scopes nest. Inside the scope an <c>await</c> comes back to the running script.
        /// </summary>
        internal readonly struct RunningScope : IDisposable
        {
            private readonly ScriptComponent previous;
            private readonly SynchronizationContext previousContext;

            internal RunningScope(ScriptComponent script)
            {
                previous = running;
                previousContext = SynchronizationContext.Current;
                running = script;
                SynchronizationContext.SetSynchronizationContext(AwaitableScheduler.ContextFor(script));
            }

            public void Dispose()
            {
                running = previous;
                SynchronizationContext.SetSynchronizationContext(previousContext);
            }
        }

        /// <summary>
        /// The script as an error names it: its type and its entity. The type alone when the entity is gone, and off
        /// the main thread, which cannot ask for the name.
        /// </summary>
        internal string Describe()
        {
            string type = GetType().FullName;
            try
            {
                return owner.IsValid() ? $"{type} on '{owner.name}'" : type;
            }
            catch (Exception)
            {
                return type;
            }
        }

        /// <summary>
        /// What an error's text adds to a call to name the script it belongs to, " of Player on 'Hero'". Empty for
        /// a call of no script.
        /// </summary>
        internal static string DescribeOwner(ScriptComponent script)
        {
            return script is null ? string.Empty : $" of {script.Describe()}";
        }

        private ScriptSynchronizationContext m_synchronizationContext;

        /// <summary>
        /// Cancelled when this script is destroyed, before its <see cref="OnDestroy"/>, and when play
        /// stops; already cancelled outside play. Pass it to awaited calls (<see cref="Awaitable"/> waits,
        /// <c>Task.Delay</c>, <c>Task.Run</c>) so they stop with the script: the code awaiting them then
        /// resumes cancelled at once, and its catch and finally blocks run. The waits of a destroyed
        /// script end cancelled even without it. It can be read from any thread.
        /// </summary>
        public CancellationToken destroyCancellationToken => synchronizationContext.token;

        /// <summary>
        /// The context this script's awaited code comes back to: made on first use, from any thread, and
        /// the first one made is kept. One made outside play is closed and gives way to one of the play
        /// session the script then runs in; the context of a session that ended stays closed.
        /// </summary>
        internal ScriptSynchronizationContext synchronizationContext
        {
            get
            {
                ScriptSynchronizationContext context = Volatile.Read(ref m_synchronizationContext);
                ScriptSynchronizationContext session = AwaitableScheduler.sessionContext;
                if (context != null && (context.session != null || session == null))
                {
                    return context;
                }
                var created = new ScriptSynchronizationContext(this, session);
                ScriptSynchronizationContext found = Interlocked.CompareExchange(ref m_synchronizationContext, created, context);
                return found == context ? created : found;
            }
        }

        /// <summary>
        /// Called when the script is created. Override this method to initialize resources or data.
        /// OnCreate is called when the script is first loaded, or when an object it is attached to is instantiated
        /// It only gets called once on each script, and only after other objects are initialised.
        /// This means that it is safe to create references to other game objects and components in OnCreate.
        /// </summary>
        public virtual void OnCreate()
        {
        }

        /// <summary>
        /// Called when the script or entity is enabled. Override this method to initialize resources or data.
        /// </summary>
        public virtual void OnEnable()
        {
        }

        /// <summary>
        /// Called when the script or entity is disabled. Override this method to clean up resources or data.
        /// </summary>
        public virtual void OnDisable()
        {
        }

        /// <summary>
        /// Called when the script starts execution. Override this method to set up logic at the start.
        /// Start is called once, before any Update methods and after OnCreate.
        /// It works in much the same way as OnCreate, with a few key differences.
        /// Unlike OnCreate, Start will not be called if the script is disabled.
        /// </summary>
        public virtual void OnStart()
        {
        }

        /// <summary>
        /// Called when the script is destroyed. Override this method to clean up resources or data.
        /// </summary>
        public virtual void OnDestroy()
        {
        }

        /// <summary>
        /// Called when another entity enters a sensor attached to this entity.
        /// </summary>
        /// <param name="collision">Details of the collision, including the other entity and contact points.</param>
        public virtual void OnSensorEnter(Collision collision)
        {
        }

        /// <summary>
        /// Called when another entity exits a sensor attached to this entity.
        /// </summary>
        /// <param name="collision">Details of the collision, including the other entity and contact points.</param>
        public virtual void OnSensorExit(Collision collision)
        {
        }

        /// <summary>
        /// Called when this entity begins a collision with another entity: a body, a character, a terrain, the plants
        /// of a Foliage or a destructible.
        /// </summary>
        /// <param name="collision">Details of the collision, including the other entity and contact points.</param>
        public virtual void OnCollisionEnter(Collision collision)
        {
        }

        /// <summary>
        /// Called when this entity ends a collision with another entity.
        /// </summary>
        /// <param name="collision">Details of the collision, including the other entity and contact points.</param>
        public virtual void OnCollisionExit(Collision collision)
        {
        }

        /// <summary>
        /// Called once a frame with what happened to the particles of an emitter on this entity (or on a child without
        /// scripts of its own) since the last call: the births, deaths and collisions its
        /// <see cref="ParticleEmitterComponent.sendEvents"/> asks for. Runs before <see cref="OnUpdate"/>, the frame
        /// after they happened.
        /// </summary>
        /// <param name="batch">The emitter and its events, oldest first.</param>
        public virtual void OnParticleEvents(ParticleEventBatch batch)
        {
        }

        /// <summary>
        /// Called once a frame for each emitter whose particles touched a collider of this entity (or of a child without
        /// scripts of its own), when that emitter's <see cref="ParticleEmitterComponent.notifyHitEntities"/> is on.
        /// Runs before <see cref="OnUpdate"/>, the frame after the particles touched.
        /// </summary>
        /// <param name="batch">The emitter and its collisions with this entity and its children, oldest first: each
        /// event's entity is the one whose collider was touched. The emitter's entity may have been destroyed since.</param>
        public virtual void OnParticleHits(ParticleEventBatch batch)
        {
        }

        /// <summary>
        /// Called when a joint breaks: on the joint's own entity and on both bodies it held together.
        /// </summary>
        /// <param name="jointBreak">The joint, its bodies and the force that broke it.</param>
        public virtual void OnJointBreak(JointBreak jointBreak)
        {
        }

        /// <summary>
        /// Called on a destructible's entity when a part breaks off it, after the physics step it broke in. Parts lighter
        /// than the component's Break Event Min Mass raise none.
        /// </summary>
        /// <param name="destructibleBreak">Where the part is, how it moves, its mass and its pieces.</param>
        public virtual void OnBreak(DestructibleBreak destructibleBreak)
        {
        }

        /// <summary>
        /// Called when animation playback on this entity (or on a child without scripts of its own)
        /// crosses an event authored on a clip. Runs before <see cref="OnUpdate"/> in the frame the
        /// event was crossed. A public method named exactly like the event is called as well.
        /// </summary>
        /// <param name="animationEvent">The event and the clip, layer and weight it fired from.</param>
        public virtual void OnAnimationEvent(AnimationEvent animationEvent)
        {
        }

        /// <summary>
        /// Called when a layer of the <see cref="AnimationComponent.controller"/> of this entity (or of a child without
        /// scripts of its own) begins to play a state: when a crossfade to it starts. A state that is entered again
        /// while it plays is left first. Runs before <see cref="OnUpdate"/> in the frame it happened.
        /// </summary>
        /// <param name="stateEvent">The state, its tag and its layer.</param>
        public virtual void OnAnimationStateEnter(AnimationStateEvent stateEvent)
        {
        }

        /// <summary>
        /// Called when a layer plays a state no more: the crossfade from it, or the fade out of the layer, is done or
        /// was cut short, or the controller was replaced. Every <see cref="OnAnimationStateEnter"/> is followed by one
        /// of these, unless the entity is destroyed first.
        /// </summary>
        /// <param name="stateEvent">The state, its tag and its layer.</param>
        public virtual void OnAnimationStateExit(AnimationStateEvent stateEvent)
        {
        }

        /// <summary>
        /// Called every frame the animation of this entity (or of a child without scripts of its own) has root motion,
        /// while <see cref="AnimationComponent.applyRootMotion"/> is on. A script that overrides this moves the
        /// character itself: the engine then applies neither the step nor the turn. Runs before <see cref="OnUpdate"/>.
        /// </summary>
        /// <param name="motion">The frame's step and turn, in world space.</param>
        public virtual void OnRootMotion(RootMotion motion)
        {
        }

        /// <summary>
        /// Called on every enabled script that has started when the application goes into the background
        /// (<paramref name="paused"/> true) and when it comes back: a phone's home button, a browser tab hidden or
        /// closed. Save here what must outlive the session: a phone or a browser may end the application in the
        /// background without another call. In the browser a hidden tab keeps what is saved here, but a tab that
        /// closes can get this call as it unloads, when the browser no longer stores files: in the browser, save what
        /// must outlive the page when it changes too.
        /// </summary>
        /// <param name="paused">True as the application goes into the background, false as it comes back.</param>
        public virtual void OnApplicationPause(bool paused)
        {
        }

        /// <summary>
        /// Called on every frame update. Override this method to implement frame-based logic.
        /// </summary>
        public virtual void OnUpdate()
        {
        }

        /// <summary>
        /// A framerate-idependent interval update when physics calculations are performed. Override this method to implement frame-based logic.
        /// </summary>
        public virtual void OnFixedUpdate()
        {
        }

        /// <summary>
        /// Called on every frame update after other updates are finished. Override this method to implement frame-based logic.
        /// </summary>
        public virtual void OnLateUpdate()
        {
        }

        /// <summary>
        /// Called in every frame, in edit mode and in play, on the scripts of every active entity: draw
        /// with <see cref="Gizmos"/> what the script works with (a range, a path, a spawn area), so it shows in the
        /// Scene view without selecting anything. The shapes last one frame, whatever duration they ask for. Only draw
        /// here: what this method changes is not recorded for undo. The Scripts row of the Scene view's Gizmos menu
        /// turns these calls on and off, and a deployed game never makes them.
        /// </summary>
        /// <example><code>
        /// public override void OnDrawGizmos()
        /// {
        ///     Gizmos.DrawWireSphere(transform.position, 0.5f, Color.green);
        /// }
        /// </code></example>
        public virtual void OnDrawGizmos()
        {
        }

        /// <summary>
        /// Called in every frame, in edit mode and in play, on the scripts of the selected entities: draw
        /// with <see cref="Gizmos"/> what only matters while the entity is selected (its reach, its targets). The
        /// shapes last one frame, whatever duration they ask for. Only draw here: what this method changes is not
        /// recorded for undo. The Scripts row of the Scene view's Gizmos menu turns these calls on and off, and a
        /// deployed game never makes them.
        /// </summary>
        /// <example><code>
        /// public override void OnDrawGizmosSelected()
        /// {
        ///     Gizmos.DrawWireSphere(transform.position, range, Color.yellow);
        /// }
        /// </code></example>
        public virtual void OnDrawGizmosSelected()
        {
        }

        /// <summary>
        /// Called after the script's values change: an edit in the Inspector or by a tool, its undo and
        /// redo, a paste or a reset, a scene or prefab with the script opening, and the scripts reloading. Keep values
        /// in range here, derive the values that follow from others, and call <see cref="WarnField"/> on a value that
        /// is allowed but will not do what it asks for. What it changes in this script is part of the edit: an undo
        /// puts the edited values back and runs it again. It also runs while playing, after the Inspector or a tool
        /// edits the running script, but not for scripts the game itself creates or loads. Read and write this
        /// script's own values only: in edit mode the game has not started. A deployed game never calls it.
        /// </summary>
        /// <example><code>
        /// public override void OnValidate()
        /// {
        ///     fireRate = Mathf.Max(0.1f, fireRate);
        ///     if (range > 40.0f)
        ///         WarnField(nameof(range), "Targets past 40 m are outside the turret camera's view.");
        /// }
        /// </code></example>
        public virtual void OnValidate()
        {
        }

        /// <summary>
        /// Warns about the value of one of this script's public fields or properties: the Inspector shows
        /// <paramref name="message"/> under its row, with the row's label in the warning colour, and tools read it in
        /// the script's notes. Only <see cref="OnValidate"/> warns: each run replaces the warnings of the run before,
        /// and a call anywhere else does nothing.
        /// </summary>
        /// <param name="field">The member's name, written as <c>nameof(range)</c>.</param>
        /// <param name="message">What is wrong with the value, in full sentences.</param>
        protected void WarnField(string field, string message)
        {
            if (t_fieldWarnings == null || !ReferenceEquals(t_validated, this))
            {
                return;
            }
            t_fieldWarnings.Add(new FieldWarning(field ?? "", message ?? ""));
        }

        /// <summary>
        /// Starts a coroutine owned by this component: it runs up to its first <c>yield return</c>
        /// now, then one step per frame after the scripts' updates. It stops when this component is
        /// disabled or destroyed. See <see cref="Coroutine"/> for what a coroutine can yield.
        /// </summary>
        /// <example><code>
        /// IEnumerator Blink(ModelComponent model)
        /// {
        ///     for (int i = 0; i &lt; 6; i++)
        ///     {
        ///         model.enabled = !model.enabled;
        ///         yield return new WaitForSeconds(0.2f);
        ///     }
        /// }
        /// StartCoroutine(Blink(owner.GetComponent&lt;ModelComponent&gt;()));
        /// </code></example>
        /// <param name="routine">The iterator to run.</param>
        /// <returns>The coroutine, to stop it or to wait for it from another coroutine.</returns>
        public Coroutine StartCoroutine(IEnumerator routine)
        {
            return CoroutineScheduler.Start(this, routine);
        }

        /// <summary>
        /// Stops a coroutine started with <see cref="StartCoroutine"/>.
        /// </summary>
        /// <param name="coroutine">The coroutine to stop; null is ignored.</param>
        public void StopCoroutine(Coroutine coroutine)
        {
            coroutine?.Stop();
        }

        /// <summary>
        /// Stops every coroutine this component started.
        /// </summary>
        public void StopAllCoroutines()
        {
            CoroutineScheduler.StopAll(this);
        }

        /// <summary>
        /// Calls an action after a delay of game time. Runs as a coroutine, so it is cancelled
        /// with <see cref="StopCoroutine"/> or when this component is disabled or destroyed.
        /// </summary>
        /// <param name="delay">Seconds of game time before the call; 0 calls at the next coroutine step, after the scripts' updates.</param>
        /// <param name="action">The action to call.</param>
        public Coroutine Invoke(float delay, Action action)
        {
            if (action == null)
            {
                throw new ArgumentNullException(nameof(action));
            }
            return StartCoroutine(InvokeRoutine(delay, action));
        }

        /// <summary>
        /// Calls an action after a delay, then again every interval of game time until stopped.
        /// </summary>
        /// <param name="delay">Seconds of game time before the first call.</param>
        /// <param name="interval">Seconds of game time between calls; 0 or less calls every frame.</param>
        /// <param name="action">The action to call.</param>
        public Coroutine InvokeRepeating(float delay, float interval, Action action)
        {
            if (action == null)
            {
                throw new ArgumentNullException(nameof(action));
            }
            return StartCoroutine(InvokeRepeatingRoutine(delay, interval, action));
        }

        private static IEnumerator InvokeRoutine(float delay, Action action)
        {
            yield return new WaitForSeconds(delay);
            action();
        }

        private static IEnumerator InvokeRepeatingRoutine(float delay, float interval, Action action)
        {
            yield return new WaitForSeconds(delay);
            var wait = interval > 0.0f ? new WaitForSeconds(interval) : null;
            while (true)
            {
                action();
                yield return wait;
            }
        }

        /// <summary>
        /// Internal method invoked when the script is created. Calls <see cref="OnCreate"/> and subscribes <see cref="OnUpdate"/> to the update system.
        /// </summary>
        private void internal_n2m_on_create()
        {
            using (Run(this))
            {
                OnCreate();
            }
        }

        /// <summary>
        /// Internal method invoked when the script is enabled. Calls <see cref="OnEnable"/>.
        /// </summary>
        private void internal_n2m_on_enable()
        {
            if(m_started)
            {
                SystemManager.ScriptManager.Add(this);
            }
            using (Run(this))
            {
                OnEnable();
            }
        }

        /// <summary>
        /// Internal method invoked when the script is disabled. Calls <see cref="OnDisable"/>.
        /// </summary>
        private void internal_n2m_on_disable()
        {
            SystemManager.ScriptManager.Remove(this);
            CoroutineScheduler.StopAll(this);
            using (Run(this))
            {
                OnDisable();
            }
        }

        /// <summary>
        /// Internal method invoked when the script starts. Calls <see cref="OnStart"/>.
        /// </summary>
        private void internal_n2m_on_start()
        {
            m_started = true;
            SystemManager.ScriptManager.Add(this);
            using (Run(this))
            {
                OnStart();
            }
        }

        /// <summary>
        /// Internal method invoked when the script is destroyed. Calls <see cref="OnDestroy"/> and unsubscribes <see cref="OnUpdate"/> from the update system.
        /// Also ends the UI event subscriptions this script made, so callbacks cannot pin destroyed scripts,
        /// and its async work: its destroy token is cancelled and its waits end cancelled, so the code
        /// awaiting them runs its catch and finally blocks, and the rest of its async work is dropped.
        /// </summary>
        private void internal_n2m_on_destroy()
        {
            SystemManager.ScriptManager.Remove(this);
            CoroutineScheduler.StopAll(this);
            UIEventManager.UnsubscribeAllForScript(this);
            Screen.ForgetScript(this);
            UIDataModels.ForgetScript(this);
            AwaitableScheduler.OnScriptDestroyed(this);
            using (Run(this))
            {
                OnDestroy();
            }
        }

        /// <summary>
        /// Internal method invoked when another entity enters a sensor attached to this entity. Calls <see cref="OnSensorEnter"/>.
        /// </summary>
        /// <param name="entity">The entity that entered the sensor.</param>
        /// <param name="contactData">The serialized contact data for the sensor.</param>
        private void internal_n2m_on_sensor_enter(Entity entity, byte[] contactData)
        {
            Collision collision = new Collision
            {
                entity = entity,
                contacts = contactData.ToStructArray<ContactPoint>()
            };

            using (Run(this))
            {
                OnSensorEnter(collision);
            }
        }

        /// <summary>
        /// Internal method invoked when another entity exits a sensor attached to this entity. Calls <see cref="OnSensorExit"/>.
        /// </summary>
        /// <param name="entity">The entity that exited the sensor.</param>
        private void internal_n2m_on_sensor_exit(Entity entity, byte[] contactData, byte reason)
        {
            Collision collision = new Collision
            {
                entity = entity,
                contacts = contactData.ToStructArray<ContactPoint>(),
                reason = (ContactEndReason)reason
            };

            using (Run(this))
            {
                OnSensorExit(collision);
            }
        }

        /// <summary>
        /// Internal method invoked when this entity begins a collision. Converts contact data and calls <see cref="OnCollisionEnter"/>.
        /// </summary>
        /// <param name="entity">The other entity involved in the collision.</param>
        /// <param name="contactData">The serialized contact data for the collision.</param>
        private void internal_n2m_on_collision_enter(Entity entity, byte[] contactData)
        {
            Collision collision = new Collision
            {
                entity = entity,
                contacts = contactData.ToStructArray<ContactPoint>()
            };

            using (Run(this))
            {
                OnCollisionEnter(collision);
            }
        }

        /// <summary>
        /// Internal method invoked with an emitter's particle events. Converts them and calls <see cref="OnParticleEvents"/>.
        /// </summary>
        private void internal_n2m_on_particle_events(Entity emitter, byte[] eventData)
        {
            var batch = new ParticleEventBatch
            {
                emitter = emitter,
                events = eventData.ToStructArray<ParticleEvent>()
            };

            using (Run(this))
            {
                OnParticleEvents(batch);
            }
        }

        /// <summary>
        /// Internal method invoked with the particles of an emitter that touched this entity. Converts them and calls
        /// <see cref="OnParticleHits"/>.
        /// </summary>
        private void internal_n2m_on_particle_hits(Entity emitter, byte[] eventData)
        {
            var batch = new ParticleEventBatch
            {
                emitter = emitter,
                events = eventData.ToStructArray<ParticleEvent>()
            };

            using (Run(this))
            {
                OnParticleHits(batch);
            }
        }

        /// <summary>
        /// Internal method invoked when this entity ends a collision. Converts contact data and calls <see cref="OnCollisionExit"/>.
        /// </summary>
        /// <param name="entity">The other entity involved in the collision.</param>
        /// <param name="contactData">The serialized contact data for the collision.</param>
        private void internal_n2m_on_collision_exit(Entity entity, byte[] contactData, byte reason)
        {
            Collision collision = new Collision
            {
                entity = entity,
                contacts = contactData.ToStructArray<ContactPoint>(),
                reason = (ContactEndReason)reason
            };

            using (Run(this))
            {
                OnCollisionExit(collision);
            }
        }

        /// <summary>
        /// Internal method invoked when a joint this entity takes part in breaks. Calls <see cref="OnJointBreak"/>.
        /// </summary>
        private void internal_n2m_on_joint_break(Entity joint, Entity bodyA, Entity bodyB, float force, float torque)
        {
            JointBreak jointBreak = new JointBreak
            {
                joint = joint,
                bodyA = bodyA,
                bodyB = bodyB,
                force = force,
                torque = torque
            };

            using (Run(this))
            {
                OnJointBreak(jointBreak);
            }
        }

        /// <summary>
        /// Internal method invoked when a part breaks off the destructible on this entity. Calls <see cref="OnBreak"/>.
        /// </summary>
        private void internal_n2m_on_destructible_break(Entity destructible, float positionX, float positionY,
                                                        float positionZ, float velocityX, float velocityY,
                                                        float velocityZ, float mass, float volume, int pieceCount)
        {
            DestructibleBreak destructibleBreak = new DestructibleBreak
            {
                entity = destructible,
                position = new Vector3(positionX, positionY, positionZ),
                velocity = new Vector3(velocityX, velocityY, velocityZ),
                mass = mass,
                volume = volume,
                pieceCount = pieceCount
            };

            using (Run(this))
            {
                OnBreak(destructibleBreak);
            }
        }

        /// <summary>
        /// Internal method invoked when animation playback crosses a clip event. Calls
        /// <see cref="OnAnimationEvent"/> and the public method named like the event, if any.
        /// </summary>
        private void internal_n2m_on_animation_event(string name, string stringParameter, float floatParameter,
                                                     int intParameter, int layer, float weight, Guid clip,
                                                     string clipName)
        {
            AnimationEvent animationEvent = new AnimationEvent
            {
                name = name,
                stringParameter = stringParameter,
                floatParameter = floatParameter,
                intParameter = intParameter,
                layer = layer,
                weight = weight,
                clip = clip == Guid.Empty ? null : new AnimationClip { uid = clip },
                clipName = clipName
            };

            using (Run(this))
            {
                OnAnimationEvent(animationEvent);
                AnimationEventHandlers.Handler handler = AnimationEventHandlers.Find(GetType(), name);
                if (handler.method != null)
                {
                    AnimationEventHandlers.Invoke(this, handler, animationEvent);
                }
            }
        }

        /// <summary>
        /// Internal method invoked when a controller enters a state (<paramref name="entered"/> is not 0) or leaves
        /// one. Calls <see cref="OnAnimationStateEnter"/> or <see cref="OnAnimationStateExit"/>.
        /// </summary>
        private void internal_n2m_on_animation_state(Entity animated, int entered, int layer, string state, string tag)
        {
            var stateEvent = new AnimationStateEvent { entity = animated, state = state, tag = tag, layer = layer };
            using (Run(this))
            {
                if (entered != 0)
                {
                    OnAnimationStateEnter(stateEvent);
                }
                else
                {
                    OnAnimationStateExit(stateEvent);
                }
            }
        }

        /// <summary>
        /// Internal method invoked with a frame's root motion. Calls <see cref="OnRootMotion"/>.
        /// </summary>
        private void internal_n2m_on_root_motion(Entity animated, Vector3 move, Quaternion turn)
        {
            using (Run(this))
            {
                OnRootMotion(new RootMotion { entity = animated, move = move, turn = turn });
            }
        }

        /// <summary>
        /// Internal method the host invokes in every frame to draw this script's gizmos: calls
        /// <see cref="OnDrawGizmosSelected"/> when <paramref name="selected"/> is not 0, else <see cref="OnDrawGizmos"/>.
        /// An exception reaches the host, which logs it and skips the hook until a scene is edited, play starts or the
        /// scripts reload.
        /// </summary>
        private void internal_n2m_draw_gizmos(int selected)
        {
            using (Run(this))
            {
                if (selected != 0)
                {
                    OnDrawGizmosSelected();
                }
                else
                {
                    OnDrawGizmos();
                }
            }
        }

        /// <summary>
        /// Internal method the host invokes after this script's values change: runs <see cref="OnValidate"/> with the
        /// script as the running one and returns the warnings it gave, one per line, "note TAB member TAB message", or
        /// "unknown TAB member TAB message" for a name that is not a public field or property of the script. An
        /// exception reaches the host, which logs it.
        /// </summary>
        private string internal_n2m_validate()
        {
            System.Collections.Generic.List<FieldWarning> previousWarnings = t_fieldWarnings;
            ScriptComponent previousValidated = t_validated;
            var warnings = new System.Collections.Generic.List<FieldWarning>();
            t_fieldWarnings = warnings;
            t_validated = this;
            try
            {
                using (Run(this))
                {
                    OnValidate();
                }
            }
            finally
            {
                t_fieldWarnings = previousWarnings;
                t_validated = previousValidated;
            }
            var lines = new StringBuilder();
            foreach (FieldWarning warning in warnings)
            {
                lines.Append(HasMember(warning.field) ? "note" : "unknown")
                     .Append('\t').Append(warning.field.Replace('\t', ' ').Replace('\n', ' '))
                     .Append('\t').Append(warning.message.Replace('\t', ' ').Replace('\r', ' ').Replace('\n', ' '))
                     .Append('\n');
            }
            return lines.ToString();
        }

        /// <summary>Whether <paramref name="name"/> names a public instance field or property of this script.</summary>
        private bool HasMember(string name)
        {
            const BindingFlags flags = BindingFlags.Public | BindingFlags.Instance;
            Type type = GetType();
            if (type.GetField(name, flags) != null)
            {
                return true;
            }
            foreach (PropertyInfo property in type.GetProperties(flags))
            {
                if (property.Name == name)
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>
        /// Internal method invoked by the authoring tools to call a public instance method of this script by
        /// name. The arguments arrive encoded and separated as UIDataModels encodes values; a number
        /// list ("x,y,z") fills a vector or colour parameter. Missing trailing arguments take their
        /// defaults, and the first overload whose parameters the arguments convert to runs.
        /// </summary>
        /// <returns>{"result":value} (null for a void method) or {"error":"message"} as JSON.</returns>
        private string internal_n2m_invoke(string name, string arguments)
        {
            object[] values = UIDataModels.DecodeList(arguments);
            foreach (MethodInfo method in GetType().GetMethods(BindingFlags.Public | BindingFlags.Instance))
            {
                if (method.Name != name || method.IsGenericMethodDefinition ||
                    !TryBuildInvokeArguments(method.GetParameters(), values, out object[] parameters))
                {
                    continue;
                }
                object result;
                using (Run(this))
                {
                    try
                    {
                        result = method.Invoke(this, parameters);
                    }
                    catch (TargetInvocationException ex)
                    {
                        Exception inner = ex.InnerException ?? ex;
                        return MakeInvokeError($"{name} threw {inner.GetType().Name}: {inner.Message}");
                    }
                }
                var json = new StringBuilder("{\"result\":");
                UIDataModels.AppendJsonValue(json, result, InvokeResultDepth, InvokeResultItems);
                return json.Append('}').ToString();
            }
            foreach (MethodInfo method in GetType().GetMethods(BindingFlags.Public | BindingFlags.Static))
            {
                if (method.Name == name)
                {
                    return MakeInvokeError($"{GetType().FullName}.{name} is static; this calls methods of the running " +
                                           "script instance");
                }
            }
            return MakeInvokeError($"{GetType().FullName} has no public method {name} taking {values.Length} " +
                                   "argument(s) of types they convert to");
        }

        /// <summary>
        /// Internal method the host invokes to run a <see cref="ContextMenuAttribute"/> command of this script, with
        /// the script as the running one. An exception the command throws reaches the host, which reports it with
        /// the script line.
        /// </summary>
        /// <returns>"result TAB value as JSON" (null for a void method), or "refused TAB message" when the script has
        /// no such command.</returns>
        private string internal_n2m_run_command(string method)
        {
            return ScriptCommands.RunContextMenu(this, method);
        }

        /// <summary>
        /// The arguments for @p parameters from the decoded @p values, or false when they do not fit.
        /// </summary>
        private static bool TryBuildInvokeArguments(ParameterInfo[] parameters, object[] values, out object[] arguments)
        {
            arguments = null;
            if (values.Length > parameters.Length)
            {
                return false;
            }
            var converted = new object[parameters.Length];
            for (int i = 0; i < parameters.Length; i++)
            {
                if (i >= values.Length)
                {
                    if (!parameters[i].HasDefaultValue)
                    {
                        return false;
                    }
                    converted[i] = parameters[i].DefaultValue;
                    continue;
                }
                try
                {
                    converted[i] = ConvertInvokeArgument(values[i], parameters[i].ParameterType);
                }
                catch (Exception)
                {
                    return false;
                }
            }
            arguments = converted;
            return true;
        }

        /// <summary>
        /// A value for a parameter of @p type: a "x,y,..." number list fills a struct through its
        /// constructor taking that many floats (Vector2, Vector3, Vector4, Color, Quaternion); anything
        /// else converts as a UI event argument does.
        /// </summary>
        private static object ConvertInvokeArgument(object value, Type type)
        {
            if (value is string text && type.IsValueType && !type.IsPrimitive && !type.IsEnum)
            {
                string[] parts = text.Split(',');
                var components = new object[parts.Length];
                var componentTypes = new Type[parts.Length];
                for (int i = 0; i < parts.Length; i++)
                {
                    components[i] = float.Parse(parts[i], NumberStyles.Float, CultureInfo.InvariantCulture);
                    componentTypes[i] = typeof(float);
                }
                ConstructorInfo constructor = type.GetConstructor(componentTypes);
                if (constructor != null)
                {
                    return constructor.Invoke(components);
                }
            }
            return UIDataModels.ConvertTo(value, type);
        }

        private static string MakeInvokeError(string message)
        {
            var json = new StringBuilder("{\"error\":");
            UIDataModels.AppendJsonString(json, message);
            return json.Append('}').ToString();
        }
    }
}

