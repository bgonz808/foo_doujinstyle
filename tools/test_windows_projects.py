"""Ensure Visual Studio project references and custom targets remain well-formed."""
from pathlib import Path
import re
import xml.etree.ElementTree as ET
import unittest

ROOT = Path(__file__).resolve().parent.parent / "native"
NS = "{http://schemas.microsoft.com/developer/msbuild/2003}"


class WindowsProjectLayoutTests(unittest.TestCase):
    def test_projects(self):
        for filename in ("foo_doujinstyle.vcxproj", "publish_references.vcxproj"):
            with self.subTest(project=filename):
                root = ET.parse(ROOT / filename).getroot()
                self.assertEqual(root.tag, NS + "Project")
                link_targets = [node for node in root.findall(NS + "Target")
                                if node.attrib.get("Name") == "EmitSourceLink"]
                self.assertEqual(len(link_targets), 1)
                self.assertEqual(len(link_targets[0].findall(NS + "Exec")), 1)
                self.assertEqual(len(root.findall(".//" + NS + "ProjectReference/" + NS + "Target")), 0)
        component = ET.parse(ROOT / "foo_doujinstyle.vcxproj").getroot()
        refs = component.findall(".//" + NS + "ProjectReference")
        self.assertEqual(len(refs), 5)
        self.assertTrue(all(ref.find(NS + "Project") is not None and
                            (ref.find(NS + "Project").text or "").startswith("{")
                            for ref in refs))

    def test_sqlite_has_one_shared_compile_owner(self):
        shared = ET.parse(ROOT / "sqlite_shared.vcxproj").getroot()
        self.assertEqual([n.get("Include") for n in shared.findall(".//" + NS + "ClCompile") if n.get("Include")],
                         ["sqlite_amalgamation.c"])
        self.assertEqual(shared.find(".//" + NS + "ConfigurationType").text, "StaticLibrary")
        # USER DECISION 2026-12-07 (#179): the worker carries a static C++ runtime (it runs outside foobar2000's
        # folder, where the runtime foobar2000 ships is not found); its libraries match. No SQLite object links
        # into the component DLL, which keeps the dynamic runtime.
        self.assertEqual(shared.find(".//" + NS + "RuntimeLibrary").text, "MultiThreaded")
        self.assertEqual(shared.find(".//" + NS + "ControlFlowGuard").text, "Guard")
        self.assertEqual(shared.find(".//" + NS + "SDLCheck").text, "true")
        self.assertEqual(shared.find(".//" + NS + "BufferSecurityCheck").text, "true")
        self.assertTrue(any("/Qspectre" in (n.text or "") for n in shared.findall(".//" + NS + "AdditionalOptions")))
        self.assertTrue(any("-mspeculative-load-hardening" in (n.text or "") for n in shared.findall(".//" + NS + "AdditionalOptions")))
        self.assertTrue(any(n.get("Name") == "PrepareSharedSQLite" for n in shared.findall(NS + "Target")))
        guid = shared.find(".//" + NS + "ProjectGuid").text
        for name in ("foo_doujinstyle.vcxproj", "publish_references.vcxproj"):
            root = ET.parse(ROOT / name).getroot()
            self.assertFalse(any(n.get("Include") == "sqlite_amalgamation.c"
                                 for n in root.findall(".//" + NS + "ClCompile")))
            refs = [n for n in root.findall(".//" + NS + "ProjectReference")
                    if n.get("Include") == "sqlite_shared.vcxproj"]
            self.assertEqual(len(refs), 1)
            self.assertEqual(refs[0].find(NS + "Project").text, guid)
            self.assertEqual(refs[0].find(NS + "LinkLibraryDependencies").text, "true")

    def test_unrar_subset_is_a_static_library_for_the_worker_and_the_component(self):
        # Vendored UnRAR decompression units compile with the shared mitigation baseline, once for the worker and
        # once for the component, which decodes compressed RAR tracks itself.
        import sys
        sys.path.insert(0, str(ROOT))
        import unrar_source
        shared = ET.parse(ROOT / "unrar_shared.vcxproj").getroot()
        units = [Path(n.get("Include").replace("\\", "/")).name for n in shared.findall(".//" + NS + "ClCompile") if n.get("Include")]
        self.assertEqual(units, list(unrar_source.COMPILE))
        self.assertEqual(shared.find(".//" + NS + "ConfigurationType").text, "StaticLibrary")
        # The worker's static runtime (#179) unless the component asks for its own.
        self.assertEqual(shared.find(".//" + NS + "RuntimeLibrary").text, "$(DoujinUnrarRuntime)")
        defaults = [n for n in shared.findall(".//" + NS + "DoujinUnrarRuntime")]
        self.assertEqual([(n.text, n.get("Condition")) for n in defaults], [("MultiThreaded", "'$(DoujinUnrarRuntime)' == ''")])
        self.assertEqual(shared.find(".//" + NS + "ControlFlowGuard").text, "Guard")
        self.assertEqual(shared.find(".//" + NS + "SDLCheck").text, "true")
        self.assertEqual(shared.find(".//" + NS + "BufferSecurityCheck").text, "true")
        self.assertTrue(any("/Qspectre" in (n.text or "") for n in shared.findall(".//" + NS + "AdditionalOptions")))
        self.assertTrue(any("-mspeculative-load-hardening" in (n.text or "") for n in shared.findall(".//" + NS + "AdditionalOptions")))
        self.assertTrue(any(n.get("Name") == "PrepareSharedUnrar" for n in shared.findall(NS + "Target")))
        guid = shared.find(".//" + NS + "ProjectGuid").text
        worker = ET.parse(ROOT / "publish_references.vcxproj").getroot()
        refs = [n for n in worker.findall(".//" + NS + "ProjectReference") if n.get("Include") == "unrar_shared.vcxproj"]
        self.assertEqual(len(refs), 1)
        self.assertEqual(refs[0].find(NS + "Project").text, guid)
        bridge = [n for n in worker.findall(".//" + NS + "ClCompile") if n.get("Include") == "rar_unpack.cpp"]
        self.assertEqual(len(bridge), 1)
        self.assertIn("/external:W0", bridge[0].find(NS + "AdditionalOptions").text)
        component = ET.parse(ROOT / "foo_doujinstyle.vcxproj").getroot()
        refs = [n for n in component.findall(".//" + NS + "ProjectReference") if n.get("Include") == "unrar_shared.vcxproj"]
        self.assertEqual(len(refs), 1)
        self.assertEqual(refs[0].find(NS + "Project").text, guid)
        self.assertEqual(refs[0].find(NS + "AdditionalProperties").text, "DoujinUnrarRuntime=MultiThreadedDLL")
        bridge = [n for n in component.findall(".//" + NS + "ClCompile") if n.get("Include") == "rar_unpack.cpp"]
        self.assertEqual(len(bridge), 1)
        self.assertIn("/external:W0", bridge[0].find(NS + "AdditionalOptions").text)
        # The packaged license notice is the pinned archive's own license.txt, byte for byte.
        notice = dict(unrar_source.members())["license.txt"]
        self.assertEqual((ROOT / "third_party/unrar/license.txt").read_bytes(), notice)

    def test_msvc_tu_concurrency_retains_debug_info_and_mitigations(self):
        for name in ("foo_doujinstyle.vcxproj", "publish_references.vcxproj"):
            root = ET.parse(ROOT / name).getroot()
            options = root.findall(".//" + NS + "ItemDefinitionGroup/" + NS + "ClCompile/" + NS + "AdditionalOptions")
            self.assertTrue(any("/MP$(DoujinCompilerJobs) /FS" in (e.text or "") and
                                "!= 'ClangCL'" in e.get("Condition", "") for e in options))
            self.assertEqual(root.find(".//" + NS + "DebugInformationFormat").text, "ProgramDatabase")
            self.assertTrue(any("/Qspectre" in (e.text or "") for e in options))
            self.assertEqual(root.find(".//" + NS + "DoujinCompilerJobs").text, "2")
            self.assertTrue(any(e.get("Name") == "ValidateCompilerJobs" for e in root.findall(NS + "Target")))
        root = ET.parse(ROOT / "foo_doujinstyle.vcxproj").getroot()
        self.assertTrue(any("/LTCG" in (e.text or "") and "!= 'ClangCL'" in e.get("Condition", "")
                            for e in root.findall(".//" + NS + "Link/" + NS + "AdditionalOptions")))

    def test_worker_ships_under_the_component_name(self):
        # USER DECISION 2026-12-07 (#179): the worker is foo_doujinstyle_worker.exe beside foo_doujinstyle.dll.
        worker = ET.parse(ROOT / "publish_references.vcxproj").getroot()
        self.assertEqual({e.text for e in worker.iter(NS + "TargetName")}, {"foo_doujinstyle_worker"})
        links = [e.text or "" for e in worker.iter(NS + "AdditionalOptions") if "/PDBALTPATH:" in (e.text or "")]
        self.assertEqual(len(links), 1)
        self.assertIn("/PDBALTPATH:foo_doujinstyle_worker.pdb ", links[0])
        component = ET.parse(ROOT / "foo_doujinstyle.vcxproj").getroot()
        identity = [e.get("Command") for e in component.iter(NS + "Exec") if "embed_worker.py" in e.get("Command", "")]
        self.assertEqual(len(identity), 1)
        self.assertIn("$(OutDir)foo_doujinstyle_worker.exe", identity[0])
        self.assertIn('L"foo_doujinstyle_worker.exe"', (ROOT / "search.cpp").read_text(encoding="utf-8"))

    def test_binaries_name_themselves_to_windows(self):
        # USER DECISIONS 2026-12-07 (#179): both binaries carry one version-info block. An unofficial interface to
        # DoujinStyle, never presented as its product; the author and the project link are visible to whoever
        # inspects the file or the process.
        shared = (ROOT / "version_info.rc2").read_text(encoding="ascii")
        self.assertIn('#include "doujinstyle_build_version.hpp"', shared)
        self.assertIn("FILEVERSION DOUJIN_FILE_VERSION", shared)
        self.assertIn("PRODUCTVERSION DOUJIN_FILE_VERSION", shared)
        self.assertIn("FILETYPE DOUJIN_VI_FILETYPE", shared)
        for key, value in (("ProductName", '"foo_doujinstyle"'), ("CompanyName", '"github.com/bgonz808"'),
                           ("LegalCopyright", '"Copyright (c) 2026 Robert J Gonzales. MIT License."'),
                           ("Comments", '"Not affiliated with DoujinStyle. https://github.com/bgonz808/foo_doujinstyle"'),
                           ("FileDescription", "DOUJIN_VI_DESCRIPTION"), ("InternalName", "DOUJIN_VI_INTERNAL"),
                           ("OriginalFilename", "DOUJIN_VI_ORIGINAL"),
                           ("FileVersion", "DOUJIN_FULL_VERSION"), ("ProductVersion", "DOUJIN_PRODUCT_VERSION")):
            self.assertIn(f'VALUE "{key}", {value}', shared)
        binaries = (("publish_references.vcxproj", "worker_version.rc", "foo_doujinstyle catalog worker",
                     "foo_doujinstyle_worker", "VFT_APP", "GenerateBuildIdentity"),
                    ("foo_doujinstyle.vcxproj", "component_version.rc", "foo_doujinstyle foobar2000 component",
                     "foo_doujinstyle", "VFT_DLL", "PackSearchWorker"))
        for project, resource, description, internal, filetype, identity in binaries:
            with self.subTest(project=project):
                root = ET.parse(ROOT / project).getroot()
                self.assertEqual([e.get("Include") for e in root.iter(NS + "ResourceCompile") if e.get("Include")],
                                 [resource])
                target = [t for t in root.findall(NS + "Target") if t.get("Name") == identity]
                self.assertEqual(target[0].get("BeforeTargets"), "ClCompile;ResourceCompile")
                wrapper = (ROOT / resource).read_text(encoding="ascii")
                self.assertIn(f'#define DOUJIN_VI_DESCRIPTION "{description}"', wrapper)
                self.assertIn(f'#define DOUJIN_VI_INTERNAL "{internal}"', wrapper)
                extension = ".exe" if filetype == "VFT_APP" else ".dll"
                self.assertIn(f'#define DOUJIN_VI_ORIGINAL "{internal}{extension}"', wrapper)
                self.assertIn(f"#define DOUJIN_VI_FILETYPE {filetype}", wrapper)
                self.assertIn('#include "version_info.rc2"', wrapper)
        about = (ROOT / "component.cpp").read_text(encoding="utf-8")
        self.assertIn('"Not affiliated with DoujinStyle."', about)
        # USER DECISION 2026-12-07: say less; no invented terms (.djt references, indexing) in the description.
        self.assertIn('"Browse DoujinStyle releases and charts, and play tracks streamed from supported remote archives.\\n"\n'
                      '    "Open Library > Search DoujinStyle to start.\\n\\n"', about)
        self.assertNotIn(".djt track references", about)
        # USER DECISION 2026-12-07: one version line (the full build string and the architecture), the project link,
        # the license; test builds say so.
        self.assertIn('"Version: " DOUJIN_FULL_VERSION " (" DOUJIN_ABOUT_ARCH ")\\n"', about)
        for gone in ('"Component: ', '"Project revision: ', '"Build: ', '"Architecture: ', '"Source kind: ',
                     '"Git commit: ', '"Source SHA-256: ', '"Issues: ', "Standard component build",
                     "(see repository LICENSE)"):
            self.assertNotIn(gone, about)
        self.assertIn('"License: MIT\\n"', about)
        self.assertNotIn("DoujinStyle or foobar2000", about)

    def test_first_party_warns_at_level_4_and_pedantic(self):
        # USER DECISION 2026-12-07 (#182): every warning that can be on is on, as an error. MSVC /W4 and
        # -Wpedantic report nothing on first-party code (survey on #182); third-party sources keep their levels.
        for name in ("foo_doujinstyle.vcxproj", "publish_references.vcxproj"):
            with self.subTest(project=name):
                root = ET.parse(ROOT / name).getroot()
                shared = [e for group in root.iter(NS + "ItemDefinitionGroup") for compile in group.iter(NS + "ClCompile")
                          for e in compile.iter(NS + "WarningLevel")]
                self.assertEqual({e.text for e in shared}, {"Level4"})
                self.assertEqual({e.text for group in root.iter(NS + "ItemDefinitionGroup")
                                  for e in group.iter(NS + "TreatWarningAsError")}, {"true"})
                lowered = [item.get("Include") for item in root.iter(NS + "ClCompile") if item.get("Include")
                           for e in item.iter(NS + "WarningLevel") if e.text != "Level4"]
                self.assertTrue(all(path.startswith("third_party") for path in lowered), lowered)
        script = (ROOT.parent / "tools/test_portable.sh").read_text(encoding="utf-8")
        strict = [line for line in script.splitlines() if "-Wextra" in line]
        self.assertGreater(len(strict), 50)
        self.assertEqual([line[:80] for line in strict if "-Wpedantic" not in line], [])
        analysis = (ROOT / "analyze_native.py").read_text(encoding="utf-8")
        self.assertIn('"-Wall", "-Wextra", "-Wpedantic", "-Werror"', analysis)

    def test_every_portable_test_is_built_for_coverage(self):
        # USER DECISION 2026-12-07 (#42): coverage measures what every test exercises, not the worker alone.
        script = (ROOT.parent / "tools/test_portable.sh").read_text(encoding="utf-8")
        strict = [line for line in script.splitlines() if "-Wextra" in line]
        self.assertEqual([line[:80] for line in strict if "coverage_flags" not in line and '"${flags[@]}"' not in line], [])

    def test_portable_sqlite_is_compiled_once(self):
        script = (ROOT.parent / "tools/test_portable.sh").read_text(encoding="utf-8")
        self.assertEqual(script.count("native/sqlite_amalgamation.c"), 1)
        self.assertIn('"$CC" -shared build-linux/sqlite3.o -o build-linux/libsqlite3.so', script)

    def test_worker_is_built_for_size(self):
        # USER DECISION 2026-12-04 ("we could optimize around size"): the worker waits on the
        # network and the disk, not the CPU. Measured locally: /O1 saves 212 KB of the DLL (the
        # worker is embedded) and 96 KB of the package. The component keeps /O2 (playback path).
        # USER DECISION 2026-12-07: search.cpp (search window, preferences, charts) is built for size too;
        # the rest of the component, the playback path, keeps /O2.
        worker = ET.parse(ROOT / "publish_references.vcxproj").getroot()
        self.assertEqual({e.text for e in worker.iter(NS + "Optimization")}, {"MinSpace"})
        # USER DECISION 2026-12-07 (#179): the worker, whole-program optimised (73 KB smaller measured), with a
        # static C++ runtime; the component keeps the dynamic runtime foobar2000 ships.
        self.assertEqual({e.text for e in worker.iter(NS + "WholeProgramOptimization")}, {"true"})
        self.assertEqual({e.text for e in worker.iter(NS + "RuntimeLibrary")}, {"MultiThreaded"})
        component = ET.parse(ROOT / "foo_doujinstyle.vcxproj").getroot()
        project_wide = [e.text for group in component.iter(NS + "ItemDefinitionGroup")
                        for e in group.iter(NS + "Optimization")]
        self.assertEqual(set(project_wide), {"MaxSpeed"})
        per_file = {item.get("Include"): opt.text for item in component.iter(NS + "ClCompile")
                    for opt in item.iter(NS + "Optimization") if item.get("Include")}
        self.assertEqual(per_file, {"search.cpp": "MinSpace"})
        self.assertEqual({e.text for e in component.iter(NS + "RuntimeLibrary")}, {"MultiThreadedDLL"})

    def test_shipped_code_has_no_regex(self):
        # Owner direction 2026-12-04 ("we don't need regex"): MSVC's <regex> is large and the two
        # patterns were small; hand matchers are checked against them in test_hand_matchers.cpp.
        shipped = [p for p in ROOT.iterdir() if p.suffix in {".cpp", ".hpp", ".h", ".inc"} and
                   not p.name.startswith("test_")]
        self.assertTrue(shipped)
        including = [p.name for p in shipped
                     if re.search(r"^\s*#\s*include\s*<regex>", p.read_text(encoding="utf-8", errors="replace"), re.M)]
        self.assertEqual(including, [])

if __name__ == "__main__":
    unittest.main()
