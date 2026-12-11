# Navigation

Agents walk on a navigation mesh: the ground a character of a given size can stand on, cut into
polygons. The editor builds it from the scene's colliders and keeps it built as the scene changes. In
play, a crowd walks every agent on it, from a hero that follows clicks to a horde of hundreds that a
script draws itself. This page takes a scene from no mesh to a hero and a horde, then shows the
pieces a level adds: areas and costs, doors, links, ground that changes in play, and worlds too
large to build whole. It is written for people working in the editor and for agents driving the
editor over MCP; the last section maps the code for engine work.

The Navigation sample (`UnravelEngine-Sample-Navigation`) has a station for each part, and its
Crypt station puts them together in an action role-playing slice.

## Quick start

1. Give the ground and the walls colliders (a static Physics component). The mesh is built from
   what the physics stands on.
2. Add a **Nav Mesh Volume**: the Hierarchy's **+** menu (or a right-click on the scene) has **Nav
   Mesh Volume**, which fits one to the scene in whole tiles. The mesh appears in the Scene view a
   few tiles at a time; the Navigation window (**Windows > Navigation**) shows each volume's state,
   tiles and memory.
3. Save the scene. The volume keeps the key of its build, and the game loads the build by it.
4. Add a **Nav Agent** to the hero and a script that sends it where the player clicks:

```csharp
using Unravel.Core;

public class ClickToMove : ScriptComponent
{
    public Entity cameraEntity;
    private NavAgentComponent agent;
    private CameraComponent cam;

    public override void OnStart()
    {
        agent = owner.GetComponent<NavAgentComponent>();
        cam = cameraEntity.GetComponent<CameraComponent>();
    }

    public override void OnUpdate()
    {
        if (!Input.IsPressed(MouseButton.Left) || !cam.ScreenPointToRay(Input.mousePosition, out Ray ray))
            return;
        var hit = Physics.Raycast(ray, 500.0f);
        if (hit.HasValue)
            agent.SetDestination(hit.Value.point);
    }
}
```

5. Play and click the ground. The hero walks round walls and up stairs; a click off the mesh but
   within 8 m of it sends it to the nearest point it can reach.

The agent moves the entity by default. Set **Moved By** to Character Controller to let a Character
Controller move it with collisions and gravity, or to Script to read `desiredVelocity` and move it
yourself.

## Agent types and areas

Project Settings > Navigation lists the agent types (radius, height, step height, slope) and the
areas. Each agent type builds a mesh of its own: a Giant with a radius of 1.1 m does not fit
through a door a person fits through, and its paths go round by the wide gate.

An area gives ground a cost: the cost multiplies the length of a path across it. Paint ground with
a **Nav Area**: Mark Geometry makes the entity's own colliders the area (a road), Mark Volume marks
what lies inside a box or a cylinder (a swamp), Leave Out keeps the entity's geometry off the mesh. A
`NavFilter` changes costs or keeps areas off for one search or one agent.

## Doors and things that move

A **Nav Obstacle** blocks agents where it stands. While it moves, agents steer round it; once it has
stood still for its Still Time, the tiles under it are rebuilt with its shape cut out (Carve When
Still, on by default) and paths go round it. A
door is an obstacle on the door panel, slid by a lever. The volume's Runtime Updates must be
Obstacles (the default) or Geometry for tiles to rebuild in play.

## Links: drops, jumps and ladders

A **Nav Link** joins what walking does not: a gap, a ledge, a ladder, a teleporter. Its traversal
(walk, jump, drop, climb, teleport or custom) decides how agents cross it; a custom link waits for a
script to play the crossing and call `CompleteLink()`. With Generate Links on an agent type, every
tile makes one-way drops off ledges up to Max Drop and jumps over gaps up to Max Jump as it builds.
The Path Probe's Links mode shows each candidate the build tried, and why a rejected one was not
made.

A script times a crossing's animation from the agent. `linkAhead` names the next link on its way,
with the distance to it, while the agent still walks: slow down or play an anticipation there.
About one and a half radii before the link, `isOnLink` turns true and `linkPhase` goes through
`Approaching` (it slides to the start), `Waiting` (at a custom link only) and `Crossing`, the
moment a jump takes off. While it crosses, `linkProgress` rises from 0 to 1 over `linkDuration`
seconds: the normalized time of a jump or climb clip. `link` is the Nav Link's entity, where a
script of its own can say which clip a ladder plays. A horde reads the same for each member with
`NavGroup.GetLinkStates`.

```csharp
bool crossing = agent.linkPhase == NavLinkPhase.Crossing;
if (crossing && !wasCrossing)
{
    model.CrossFade(agent.linkTraversal == NavLinkTraversal.Climb ? "Climb" : "Jump", 0.1f);
}
model.SetFloat("LinkProgress", agent.linkProgress);
wasCrossing = crossing;
```

Animate a child of the agent, such as its model. With Moved By set to Agent, the agent places its
own entity on the link each frame, and an entity moved by anything else counts as a teleport: the
agent warps there and leaves the link. To move the entity itself while it crosses, set Moved By to
Script first.

## Ground that changes in play

A Nav Area that appears or moves in play changes costs at once, without a rebuild: the polygons it
covers take its area, and agents whose way crosses them search again. Burning ground is a set of
Fire areas saved switched off, so the bake leaves them out, that a script switches on in turn:

```csharp
public class BurningGround : ScriptComponent
{
    public float period = 4.0f;
    private int lit = -1;
    private float next;

    public override void OnUpdate()
    {
        if (Time.time < next) return;
        next = Time.time + period;
        var patches = transform.children;
        lit = (lit + 1) % patches.Length;
        for (int i = 0; i < patches.Length; ++i)
            patches[i].SetActive(i == lit);
    }
}
```

A polygon takes such an area whole when the shape covers half of it or it holds a fifth of the
shape, so over open ground with large polygons a small patch marks a large part of the floor. Give
each patch its own polygons: bake a Mark Volume under it of an area of your own that costs 1,
not Walkable (the sample's Paving).

A Not Walkable area in Mark Volume mode that appears in play cuts the ground under it out, like an
obstacle, when the volume's Runtime Updates is not Off.

## A horde

A `NavGroup` holds agents without entities: packs of hundreds that walk in the same crowd as the
hero and that a script draws itself. Members that follow one target share one search, so a pack
costs about what one agent does, and they settle round the target instead of piling into it.
The shared search takes the Nav Links on the way as a search of one agent would: a pack drops off
a ledge or jumps a gap toward its target when that is the shorter way.

```csharp
var pack = new NavGroup("Humanoid", capacity: 50) { speed = 4.5f };
for (int i = 0; i < 50; ++i)
    pack.Add(camp + Random.insideUnitSphere * 4.0f);
pack.Follow(hero, stopDistance: 1.2f);

// Each frame: positions at each member's number, one instanced draw for the pack.
pack.GetPositions(positions);
for (int i = 0; i < 50; ++i)
    matrices[i] = Matrix4x4.TRS(positions[i], Quaternion.identity, Vector3.one);
Graphics.DrawMeshInstanced(mesh, material, matrices, previousMatrices);
```

A group with no entities skips what each entity with a model costs every frame: its surface cards
for global illumination, its shadow caster entry and its transform. The Crypt station switches its
500 monsters between a NavGroup drawn with instanced draws, a NavGroup that moves an entity per
member, and Nav Agent components, and shows the frame's times for each. Measured in the editor on
a desktop PC, the crowd's step took the same time in all three, and the entities added about
2.5 ms to the main thread's frame.

## Large worlds

- A scene loaded additively brings its volumes and their baked tiles. They go in a few a frame,
  nearest the cameras first, and join the tiles beside them when the ground runs past the shared
  border. A script of that scene finds no mesh in its `OnStart`: it waits until
  `Navigation.SamplePosition` answers before it places agents.
- A volume with Bake set to In Game ships no file: `await Navigation.BuildAsync(token)` builds it
  from what the scene holds then, for procedural levels.
- A **Nav Build Around** on the player keeps the tiles of In Game volumes within its Build Radius
  built, and drops the ones farther than its Drop Radius, for worlds too large to build whole.
- Long paths are searched over a graph of each tile's ways across it, so a path across a large
  world stays within the search budget.

## Queries from scripts

The static `Navigation` class answers on the main thread: `SamplePosition`, `FindPath` (into a
reused `NavPath`), `FindPathAsync` (answered at a coming frame's commit point), `Raycast`,
`IsReachable`, `RandomPoint` and `FindNearestEdge`. A `NavAgentComponent` answers `SetDestination`,
`Follow`, `Stop`, `Warp`, `Push` and `await MoveToAsync(point, token)`.

## Seeing what happens

- The Navigation window lists each volume's state and memory, and its Path Probe draws a path
  between two clicks, what a point can reach, or a tile's build stages.
- The Scene view's navigation overlay draws the mesh in its areas' colours or by island; in play,
  the agents overlay draws every agent and member as a ring in its status's colour.
- The Profiler's CPU scopes under `Navigation/` time the commit point, the crowd and the rebuilds.

Agents driving the editor over MCP read its guide `navigation` (`skills_get`): it names the tools
that wait for builds, read the volumes and the crowd, and ask the mesh what a script would.

## Shipping

A deploy ships the build of every volume of the scenes it ships, and builds a volume whose saved
build is out of date. The project audit reports a stale build, two volumes on one tile, a mesh over
the platform's memory, run-time geometry updates over too many tiles, and a Nav Agent whose agent
type no volume of its scene builds.

## For engine work

| Where | What |
|-------|------|
| `engine/engine/navigation/` | the world, tiles, queries, the crowd, run-time rebuilds, the .nav file |
| `engine/engine/navigation/ecs/` | the components and the systems that sync and step them |
| `editor/editor/navigation/` | the editor's builds, overlays, Path Probe and the deploy's cook |
| `engine_data/data/scripts/scene/navigation/` | the C# API |
| `tests/tests/suites/navigation_*.cpp` | the navigation suites |

The agent skill `unravel-navigation` holds the contracts and traps.
