# API docs

This folder holds the sources and configs for the two API reference sites:

| Site             | Built by                    | Output                 | Published at                                                                     |
|------------------|-----------------------------|------------------------|----------------------------------------------------------------------------------|
| Engine C++ API   | Doxygen (`Engine-Doxyfile`) | `docs/engine-api/html` | [engine-api/html](https://unravel-dev.github.io/UnravelEngine/engine-api/html/) |
| Scripting C# API | docfx (`docfx.json`)        | `docs/_site`           | [script-api/html](https://unravel-dev.github.io/UnravelEngine/script-api/html/) |

`engine-mainpage.md` is the landing page of the C++ site. `index.md`, `toc.yml`
and `markdown/` are the landing page and guides of the Scripting site; docfx
builds only those files and the API pages it generates into `api/`. `images/` holds
the pictures of the pages, and `template/public/` what the site changes in docfx's
modern template: `main.css` (the landing page's layout) and `main.js` (the icons in
the navigation bar). The logo and the page icon are the editor's own files, copied
from where `docfx.json` names them.

docfx reads the C# API from the two projects in `scripting/`, one for each script
library: `engine-script.csproj` for game scripts and `editor-script.csproj` for
editor scripts. A script that does not compile stops the build. `filter.yml` there
names the public types the reference leaves out, and `globalNamespaceId` in
`docfx.json` puts the types without a namespace (`Vector3`, `Mathf`, `Color`) under
**Global**; without it docfx leaves them out. docfx gives that namespace no name and
breaks some links to its types, which `name_global_namespace.py` puts right between
docfx's two stages.

## Generating

`generate-api-docs.ps1` (Windows) and `generate-api-docs.sh` (Linux, macOS, Git
Bash) build both sites, or one of them:

- Doxygen with `Engine-Doxyfile` builds the Engine site into `docs/engine-api`.
- docfx with `docfx.json` builds the Scripting site into `docs/_site`.

Each build first empties its output folder, because neither tool removes pages
that no longer exist. Run the scripts from the repository root. All outputs are
gitignored.

### Prerequisites

- [Doxygen](https://www.doxygen.nl/) on `PATH` for the Engine site.
- docfx on `PATH` for the Scripting site: `dotnet tool install -g docfx`. It needs a
  .NET SDK, 10 or 11.
- Python 3 on `PATH` for the Scripting site, as `python3` (`python` on Windows).

### Options

| PowerShell    | bash            | Effect                                  |
|---------------|-----------------|-----------------------------------------|
| (none)        | (none)          | Build both sites.                       |
| `-EngineOnly` | `--engine-only` | Build only the Engine site (Doxygen).   |
| `-ScriptOnly` | `--script-only` | Build only the Scripting site (docfx).  |

### Examples

Both sites:

```bash
bash docs/generate-api-docs.sh
```

The same on Windows PowerShell. `-ExecutionPolicy Bypass` lets this one run
start the unsigned script without changing the machine's policy:

```powershell
powershell -ExecutionPolicy Bypass -File docs/generate-api-docs.ps1
```

Only the Engine C++ site:

```bash
bash docs/generate-api-docs.sh --engine-only
```

Only the Scripting C# site:

```bash
bash docs/generate-api-docs.sh --script-only
```

## Publishing

The `docs` workflow (`.github/workflows/docs.yml`) builds both sites and publishes
them to this repository's GitHub Pages. The release workflow runs it after it uploads
the packages, unless its **publish_docs** box is unticked. To publish a change between
releases, run it by hand: Actions > docs > Run workflow. With **publish** unticked it
only builds the sites.

It needs two settings of the repository, made once:

- Settings > Pages > Build and deployment > Source: **GitHub Actions**.
- Settings > Environments > `github-pages` > Deployment branches and tags: add the tag
  rule `v*`, because the release of a new version runs on its tag.

Until the first run after that, the addresses above are served from the
[unravel-dev.github.io](https://github.com/unravel-dev/unravel-dev.github.io)
repository, whose `UnravelEngine/` folder holds a copy of both sites.
