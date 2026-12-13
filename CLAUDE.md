# Claude Code Rules for Blend2D D3D12 Extension

This file defines the strict environment constraints, code formatting style, build workflows, and test execution protocols that must be adhered to at all times.

---

## 1. Code Style & Architecture Guardrails
Blend2D follows an uncompromising, highly optimized, non-allocating C++ design pattern.

* **Formatting Consistency:** Always review surrounding files before modifying or adding code. Use standard spaces (no hard tabs), matching the indentation of the parent folder.
* **Naming Conventions:** 
  * Private/internal engine types must follow structural prefixes (e.g., `BLD3D12ContextImpl`).
  * Variables use standard camelCase, while core structures mirror the `BL` naming hierarchy (e.g., `blContextFillPath`).
* **Zero Native Heap Allocations:** Never insert calls to `malloc`, `free`, `new`, or `delete` into the rendering pipeline loops. Rely strictly on the pre-allocated 128MB Transient Memory Manager or stack memory structures.
* **No Runtime Assertions:** Avoid crashing thread cycles; bubble up failures gracefully using native `BLResult` return codes (e.g., `BL_SUCCESS`, `BL_ERROR_OUT_OF_MEMORY`).

---

## 2. Tooling, Environment, & IDE Constraints

* **Native Writer Tool Only:** You must implement all code changes, edits, or workspace additions using local system file-writing mechanics (`write_file` / `edit_file`). Do not try to run external file generators or third-party text tools.
* **No Auto-Commits:** Do not execute `git commit`, `git push`, or any staging hooks automatically. All modifications must be left raw in the workspace staging zone so the engineer can inspect changes before confirming.
* **Visual Studio & Toolchain Integration:** 
  * The build pipeline targets **CMake** mapped to the native Windows MSVC compiler (`cl.exe` via Visual Studio).
  * Always use the appropriate Visual Studio Generator when verifying configurations (e.g., `cmake -G "Visual Studio 18 2026" -A x64 ..`).
  * Ensure all newly generated source and header files are correctly registered inside the target lists in `CMakeLists.txt` so they populate natively inside the Visual Studio Solution Explorer (`.sln`).

---

## 3. Build & Compile Commands

When evaluating tasks or fixing compilation bugs, rely strictly on these commands via the terminal:

* **Configure the Build Structure:**
  ```cmd
  mkdir build
  cd build
  cmake -G "Visual Studio 18 2026" -A x64 -DBL_BUILD_OPT_GPU_D3D12=ON ..
  ```
* **Compile the Target Binary:**
  ```cmd
  cmake --build . --config Release --target blend2d
  ```

---

## 4. Test Execution Protocol

Blend2D has a rigorous, zero-tolerance internal testing suite to detect geometric regressions. You must validate your progress against these binaries after every task.

* **Run Universal Unit Tests:**
  Execute the compiled test harness from the build folder to ensure basic components, math types, and memory operations are safe:
  ```cmd
  cd build\Release
  bl_test_runner.exe
  ```
* **Run Geometry & Rendering Regression Tests:**
  These tests compare rendering contexts against each other (there are no stored reference images). Build with `-DBLEND2D_TEST=ON`, then execute:
  ```cmd
  bl_test_context_simple.exe
  bl_test_context_jit.exe
  bl_test_context_mt.exe
  ```
* **Failure Handling:** If any `bl_test_context_*.exe` throws a variance mismatch flag during your task implementation, you must stop, trace the numerical rounding errors in the compute shaders, adjust the analytical antialiasing variables, and re-run until the test returns zero structural faults.

---

## 5. Progress Tracker

* After each implemented task, update `docs/project-tracker.xlsx` (Tracker sheet: status, notes, Verified; add a row for new work). Keep the Summary formulas and the Notes snapshot figures in step. Also keep `plan.md` section 7 (Progress Log) current.

---

## 6. Source Control & Repository

* **The engineer does all source control.** Never run `git add`, `git commit`, `git push`, `git remote`, `gh repo create`, branch switches, or anything else that changes the repository or its remotes, even when asked how to do it. Give the commands as instructions; the engineer runs them. Read-only commands (`git status`, `git diff`, `git log`, `git remote -v`) are fine.
* **Backup repository:** the work is stored in a private GitHub repo, `https://github.com/jimcrafton/blend2d_gpu_port`.
  * The repo already exists. The work is checked in on `master` directly (no feature branch); the engineer pushes it there.
  * Upstream Blend2D is Zlib-licensed: keep its license and copyright notices in the pushed history and files.
* **Keep out of the repository** (machine-local or generated; belong in `.gitignore`):
  * `.vs/` (Visual Studio cache, over 1 GB), `/out/`, `/build`, `/build_*` (build trees), `/3rdparty` (the local asmjit clone).
  * `.claude/settings.local.json` and, unless the engineer wants them backed up, `.mcp.json` and the `.claude/` hook scripts (machine-specific paths).
  * Never commit secrets, tokens, or keys. If a file to be added may contain one, point it out to the engineer.
* Build trees used by Claude live in its scratchpad (outside the repository), never inside the source tree.
