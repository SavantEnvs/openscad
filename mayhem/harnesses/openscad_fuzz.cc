// libFuzzer harnesses for OpenSCAD's untrusted-input surfaces. One source, one binary per
// FUZZ_MODE (set by mayhem/build.sh):
//   parse      .scad text -> lexer/parser -> AST            (parse(), as `openscad -o x.ast`)
//   eval       .scad -> instantiate -> CSG tree dump         (as `openscad -o x.csg`)
//   render     .scad -> GeometryEvaluator (Manifold) -> STL  (as `openscad -o x.stl`)
//   render_cgal  same with the CGAL backend                  (as `--backend=CGAL`)
//   stl/off/obj/3mf/svg/dxf/json/nef3  the importers that `import()` uses on a file.
//   surface_dat / surface_png  the input is the heightmap file of the fixed script
//              `surface(file="input.dat"|"input.png");`, evaluated and rendered (Manifold), so
//              SurfaceNode's .dat tokenizer / lodepng decoder run as for a downloaded model.
//   customizer .scad -> parse -> CommentParser::collectParameters (the customizer's comment
//              lexer/grammar) -> ParameterObjects::fromSourceFile, as `openscad` does on every file.
//   paramset   the input is a parameter-set JSON (`openscad -p input.json -P <set>`): read with
//              ParameterSets::readFile, every set is imported into and applied to a fixed
//              customizer script, which is then instantiated and dumped as CSG.
// The importers only take a path, so the input is written to a scratch file in $TMPDIR with the
// extension the importer expects. Global caches (geometry/CGAL/source-file) are cleared after every
// input so each result depends only on that input.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <unistd.h>

#include "core/AST.h"
#include "core/Builtins.h"
#include "core/BuiltinContext.h"
#include "core/Context.h"
#include "core/EvaluationSession.h"
#include "core/SourceFile.h"
#include "core/SourceFileCache.h"
#include "core/Tree.h"
#include "core/customizer/CommentParser.h"
#include "core/customizer/ParameterObject.h"
#include "core/customizer/ParameterSet.h"
#include "core/parsersettings.h"
#include "geometry/Geometry.h"
#include "geometry/GeometryCache.h"
#include "geometry/GeometryEvaluator.h"
#include "geometry/PolySet.h"
#include "geometry/Polygon2d.h"
#include "glview/RenderSettings.h"
#include "io/DxfData.h"
#include "io/export.h"
#include "io/import.h"
#include "openscad.h"
#include "platform/PlatformUtils.h"
#include <filesystem>
namespace fs = std::filesystem;
#include "utils/printutils.h"
#ifdef ENABLE_CGAL
#include "geometry/cgal/CGALCache.h"
#include "geometry/cgal/CGALNefGeometry.h"
#endif

#ifndef FUZZ_MODE
#error "FUZZ_MODE must be defined"
#endif
#define MODE_IS(x) (std::string(FUZZ_MODE) == x)

static std::string g_scratch;     // per-process scratch dir in $TMPDIR
static std::string g_input_path;  // scratch input file (importers / script path)
static std::string g_script_path; // scratch path of the fixed script (surface_* / paramset)

// paramset: fixed customizer script covering every parameter widget type (from upstream's
// tests/data/scad/customizer/setofparameter.scad).
static const char *kParamScript = R"SCAD(/* [Drop down box:] */
Numbers=2; // [0, 1, 2, 3]
Strings="foo"; // [foo, bar, baz]
Labeled_values=10; // [10:L, 20:M, 30:L]
Labeled_value="S"; // [S:Small, M:Medium, L:Large]
/*[ Slider ]*/
slider =34; // [10:100]
stepSlider=2; //[0:5:100]
/* [Checkbox] */
Variable = true; //comment
/*[Spinbox] */
Spinbox = 5; //23
/* [Textbox] */
String="hello"; //comment
/* [Special vector] */
Vector2=[12,34,45,23]; //any thing
Vector3=[1,2,3]; // [0:10]
nonparameter="new";
echo(String, Strings, Labeled_value, Variable, Vector2, Vector3);
cube([Numbers, slider, Spinbox]);
translate(Vector2) sphere(Labeled_values + stepSlider);
)SCAD";

static void quiet_handler(const Message&, void *) {}

static const char *ext_for_mode()
{
  const std::string m = FUZZ_MODE;
  if (m == "stl" || m == "off" || m == "obj" || m == "3mf" || m == "svg" || m == "dxf" ||
      m == "json" || m == "nef3")
    return FUZZ_MODE;
  if (m == "surface_dat") return "dat";
  if (m == "surface_png") return "png";
  if (m == "paramset") return "json";
  return "scad";
}

extern "C" int LLVMFuzzerInitialize(int *argc, char ***argv)
{
  const char *tmp = getenv("TMPDIR");
  std::string tmpl = std::string(tmp && *tmp ? tmp : "/tmp") + "/openscad_fuzz_XXXXXX";
  if (!mkdtemp(tmpl.data())) abort();
  g_scratch = tmpl;
  g_input_path = g_scratch + "/input." + ext_for_mode();
  g_script_path = g_scratch + "/main.scad";
  // Same one-time setup as openscad_main(): application path, builtins, parser library paths.
  PlatformUtils::registerApplicationPath(
    fs::weakly_canonical(fs::path(argc && *argc > 0 ? (*argv)[0] : "/mayhem/openscad")).parent_path().generic_string());
  Builtins::initialize();
  parser_init();
  set_output_handler(&quiet_handler, nullptr, nullptr);
  if (MODE_IS("render_cgal")) RenderSettings::inst()->backend3D = RenderBackend3D::CGALBackend;
  return 0;
}

static void write_input(const uint8_t *data, size_t size)
{
  std::ofstream f(g_input_path, std::ios::binary | std::ios::trunc);
  f.write(reinterpret_cast<const char *>(data), static_cast<std::streamsize>(size));
}

static void reset_state()
{
  GeometryCache::instance()->clear();
#ifdef ENABLE_CGAL
  CGALCache::instance()->clear();
#endif
  SourceFileCache::instance()->clear();
  resetSuppressedMessages();
}

static void run_script(const std::string& text, const std::string& path)
{
  SourceFile *root_file = nullptr;
  // the script's own path lives in the scratch dir, so relative include/use/import resolve there
  if (!parse(root_file, text, path, path, 0) || !root_file) {
    delete root_file;
    return;
  }
  if (MODE_IS("customizer") || MODE_IS("paramset")) {
    // as openscad.cc: annotate the AST with the customizer comments, then build the parameters
    CommentParser::collectParameters(text, root_file);
    ParameterObjects parameters = ParameterObjects::fromSourceFile(root_file);
    if (MODE_IS("customizer")) {
      ParameterSet exported = parameters.exportValues("fuzz");
      (void)exported;
      delete root_file;
      return;
    }
    ParameterSets sets;
    if (!sets.readFile(g_input_path)) {
      delete root_file;
      return;
    }
    for (const auto& set : sets) {
      parameters.importValues(set);
      parameters.apply(root_file);
    }
  }
  if (MODE_IS("parse")) {
    std::string dump = root_file->dump("");
    (void)dump;
    delete root_file;
    return;
  }
  {
    EvaluationSession session{g_scratch};
    ContextHandle<BuiltinContext> builtin_context{Context::create<BuiltinContext>(&session)};
    AbstractNode::resetIndexCounter();
    std::shared_ptr<const FileContext> file_context;
    std::shared_ptr<AbstractNode> root_node = root_file->instantiate(*builtin_context, &file_context);
    if (root_node) {
      Tree tree(root_node, g_scratch);
      if (MODE_IS("eval") || MODE_IS("paramset")) {
        std::string csg = tree.getString(*root_node, "\t");
        (void)csg;
      } else {
        GeometryEvaluator geomevaluator(tree);
        std::shared_ptr<const Geometry> geom = geomevaluator.evaluateGeometry(*tree.root(), true);
        if (geom && geom->getDimension() == 3 && !geom->isEmpty()) {
          std::ostringstream out;
          export_stl(geom, out, false);
        }
      }
    }
  }
  delete root_file;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
  static const Location loc{0, 0, 0, 0, nullptr};
  const std::string m = FUZZ_MODE;
  try {
    if (m == "parse" || m == "eval" || m == "render" || m == "render_cgal") {
      run_script(std::string(reinterpret_cast<const char *>(data), size), g_input_path);
    } else if (m == "customizer") {
      run_script(std::string(reinterpret_cast<const char *>(data), size), g_input_path);
    } else if (m == "surface_dat" || m == "surface_png") {
      write_input(data, size);
      run_script(m == "surface_dat" ? "surface(file=\"input.dat\", center=true);\n"
                                    : "surface(file=\"input.png\", center=true);\n",
                 g_script_path);
    } else if (m == "paramset") {
      write_input(data, size);
      run_script(kParamScript, g_script_path);
    } else {
      write_input(data, size);
      if (m == "stl") {
        auto ps = import_stl(g_input_path, loc);
      } else if (m == "off") {
        auto ps = import_off(g_input_path, loc);
      } else if (m == "obj") {
        auto ps = import_obj(g_input_path, loc);
      } else if (m == "3mf") {
        auto ps = import_3mf(g_input_path, loc);
      } else if (m == "svg") {
        auto p = import_svg(CurveDiscretizer(30.0), g_input_path, boost::none, boost::none, 72.0,
                            false, loc);
      } else if (m == "dxf") {
        DxfData dd(CurveDiscretizer(30.0), g_input_path);
        auto p = dd.toPolygon2d();
      } else if (m == "json") {
        EvaluationSession session{g_scratch};
        auto v = import_json(g_input_path, &session, loc);
#ifdef ENABLE_CGAL
      } else if (m == "nef3") {
        auto n = import_nef3(g_input_path, loc);
#endif
      }
    }
  } catch (const std::exception&) {
    // OpenSCAD reports user errors (and CGAL precondition failures) as C++ exceptions,
    // which its CLI catches the same way.
  }
  reset_state();
  return 0;
}
