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
        self.assertEqual(len(refs), 4)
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

    def test_unrar_subset_is_a_worker_only_static_library(self):
        # Vendored UnRAR decompression units compile once, with the shared mitigation baseline,
        # and link only into the worker (the component DLL never parses archives itself).
        import sys
        sys.path.insert(0, str(ROOT))
        import unrar_source
        shared = ET.parse(ROOT / "unrar_shared.vcxproj").getroot()
        units = [Path(n.get("Include").replace("\\", "/")).name for n in shared.findall(".//" + NS + "ClCompile") if n.get("Include")]
        self.assertEqual(units, list(unrar_source.COMPILE))
        self.assertEqual(shared.find(".//" + NS + "ConfigurationType").text, "StaticLibrary")
        self.assertEqual(shared.find(".//" + NS + "RuntimeLibrary").text, "MultiThreaded")  # the worker's (#179)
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
        # The packaged license notice is the pinned archive's own license.txt, byte for byte.
        notice = dict(unrar_source.members())["license.txt"]
        self.assertEqual((ROOT / "third_party/unrar/license.txt").read_bytes(), notice)
        component = ET.parse(ROOT / "foo_doujinstyle.vcxproj").getroot()
        self.assertFalse(any(n.get("Include") == "unrar_shared.vcxproj"
                             for n in component.findall(".//" + NS + "ProjectReference")))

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

    def test_worker_names_itself_to_windows(self):
        # USER DECISION 2026-12-07 (#179): Task Manager and file properties show what the worker is and its version.
        worker = ET.parse(ROOT / "publish_references.vcxproj").getroot()
        self.assertEqual([e.get("Include") for e in worker.iter(NS + "ResourceCompile") if e.get("Include")],
                         ["worker_version.rc"])
        identity = [t for t in worker.findall(NS + "Target") if t.get("Name") == "GenerateBuildIdentity"]
        self.assertEqual(identity[0].get("BeforeTargets"), "ClCompile;ResourceCompile")
        resource = (ROOT / "worker_version.rc").read_text(encoding="ascii")
        self.assertIn('#include "doujinstyle_build_version.hpp"', resource)
        self.assertIn("FILEVERSION DOUJIN_FILE_VERSION", resource)
        self.assertIn("PRODUCTVERSION DOUJIN_FILE_VERSION", resource)
        # USER DECISION 2026-12-07: an unofficial interface to DoujinStyle, never presented as its product.
        for key, value in (("FileDescription", '"foo_doujinstyle catalog worker"'),
                           ("ProductName", '"Unofficial DoujinStyle client for foobar2000"'),
                           ("Comments", '"Unofficial component; not affiliated with DoujinStyle or foobar2000."'),
                           ("OriginalFilename", '"foo_doujinstyle_worker.exe"'),
                           ("InternalName", '"foo_doujinstyle_worker"'),
                           ("FileVersion", "DOUJIN_FULL_VERSION"), ("ProductVersion", "DOUJIN_PRODUCT_VERSION")):
            self.assertIn(f'VALUE "{key}", {value}', resource)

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
