# editor/

The editor executable: `core/` (asset compiler, deploy, packages, project audit, update check,
sample catalog, ZIP archives) and `editor/` (hub and panels, editing actions, project handling, C# editor
scripts, navigation bakes, the MCP server).

- Editor MCP tools (`editor/editor/system/mcp/`) call the functions the UI already uses
  (`editor_actions`, `asset_actions`, panels, inspectors, `project_manager`); extract or
  extend a function instead of writing a second copy in the MCP layer. Skill
  `unravel-editor-mcp`.
- Edits the user can undo go through the actions in `editor/editor/editing/actions/`.
- The asset compiler (`editor/core/asset_compiler/`) is editor-only; the engine loads only
  compiled assets. Skill `unravel-assets`.
- Panels, inspectors and gizmos: skill `unravel-editor-panel`.
