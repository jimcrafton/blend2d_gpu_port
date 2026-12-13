// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

// Compares the Direct3D 12 rendering context (B) against the CPU raster context (A) with identical command streams.
// There are no stored reference images: like the other bl_test_context_xxx testers the reference is a live context.
// Cases the D3D12 context does not implement yet are skipped (and listed in the summary), not failed.

#include <blend2d/blend2d.h>
#include <blend2d-testing/commons/imagediff.h>
#include <blend2d-testing/tests/bl_test_context_baseapp.h>
#include <blend2d-testing/tests/bl_test_context_utilities.h>

#define _CRT_SECURE_NO_WARNINGS
#include <direct.h>
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

namespace ContextTests {

class D3D12TestApp : public BaseTestApp {
public:
  //! Default limits (levels of 255) are per command kind, measured over 36 seeded runs: fills reach 4, strokes 6. Strokes
  //! sit higher because outlines hold many thin overlapping pieces whose per-piece coverage rounding accumulates (the
  //! stroker itself is identical on both sides, only the rasterizers differ). `--max-diff` overrides both.
  uint32_t fill_max_diff = 5;
  uint32_t stroke_max_diff = 7;
  double flatten_tolerance = 0.01; //!< Applied to both contexts so the comparison measures the rasterizers, not two flatteners.
  bool bisect = false;
  const char* report_dir = nullptr;
  FILE* report_txt = nullptr;
  FILE* report_csv = nullptr;

  uint32_t passed_count {};
  uint32_t failed_count {};
  uint32_t skipped_count {};
  std::map<std::string, uint32_t> skip_reasons;

  D3D12TestApp()
    : BaseTestApp() {
    // The GPU context is slower per draw call (one submit + fence wait each) and implements solid styles only, so
    // the defaults are smaller / narrower than the CPU testers'. Everything is overridable from the command line.
    default_options.count = 100;
    default_options.style_id = StyleId::kSolid;
  }

  int help() {
    printf("Usage:\n");
    printf("  bl_test_context_d3d12 [options] [--help for help]\n");
    printf("\n");
    printf("Purpose:\n");
    printf("  Renders the same command stream with the CPU raster context (reference) and the\n");
    printf("  Direct3D 12 context and compares the pixels. Cases the D3D12 context doesn't\n");
    printf("  implement yet (non-solid styles, unsupported comp-ops) are skipped.\n");
    printf("\n");
    printf("D3D12 options:\n");
    printf("  --max-diff=<value>      - Maximum pixel difference allowed for all commands  [default: fills=%u strokes=%u]\n", fill_max_diff, stroke_max_diff);
    printf("  --report=<dir>          - Write error maps (CPU | GPU | error), report.txt and report.csv here\n");
    printf("  --tolerance=<value>     - Flatten tolerance set on BOTH contexts (0 = leave defaults) [default=%g]\n", flatten_tolerance);
    printf("  --bisect                - Bisect each mismatch to the first failing command\n");
    printf("\n");
    printf("Error map colors: black = identical, blue..cyan..yellow..red = 1..32 levels within\n");
    printf("the threshold, magenta = above the threshold (failure).\n");
    printf("\n");
    print_common_options(default_options);
    print_commands();
    print_formats();
    print_comp_ops();
    print_opacity_ops();
    print_style_ids();
    print_style_ops();
    fflush(stdout);
    return 0;
  }

  static bool is_solid(StyleId s) { return s == StyleId::kSolid || s == StyleId::kSolidOpaque; }

  //! Returns a reason when the D3D12 context cannot render the case yet, otherwise nullptr. Text is rendered since
  //! Task 6.7.
  static const char* unsupported_reason(CommandId command_id, StyleId style_id) {
    (void)command_id;
    if (!is_solid(style_id))
      return "non-solid style";
    return nullptr;
  }

  void write_report(const char* id, const char* name, const ImageUtils::DiffStats& st, const char* file) {
    if (report_txt) {
      fprintf(report_txt, "%s\n  max_diff=%u pixels_over=%llu bbox=[%d,%d]-[%d,%d] worst=(%d,%d) cpu=0x%08X gpu=0x%08X\n  %s\n",
              name, st.max_diff, (unsigned long long)st.over_count, st.min_x, st.min_y, st.max_x, st.max_y,
              st.worst_x, st.worst_y, st.worst_a, st.worst_b, file ? file : "(no image)");
    }
    if (report_csv) {
      fprintf(report_csv, "%s,%u,%llu,%d,%d,%d,%d,%d,%d,0x%08X,0x%08X,%s\n",
              id, st.max_diff, (unsigned long long)st.over_count, st.min_x, st.min_y, st.max_x, st.max_y,
              st.worst_x, st.worst_y, st.worst_a, st.worst_b, file ? file : "");
    }
  }

  static bool is_stroke(CommandId c) { return c >= CommandId::kStrokeRectI && c <= CommandId::kStrokeText; }
  uint32_t limit_for(CommandId c) const { return is_stroke(c) ? stroke_max_diff : fill_max_diff; }

  bool run_case(CommandId command_id, const TestInfo& info, ContextTester& cpu, ContextTester& gpu) {
    const uint32_t limit = limit_for(command_id);

    cpu.clear();
    cpu.seed(options.seed);
    cpu.render(command_id, options.count, options);

    gpu.clear();
    gpu.seed(options.seed);
    gpu.render(command_id, options.count, options);

    // Make sure the GPU result is in the image before comparing.
    cpu._ctx.flush(BL_CONTEXT_FLUSH_SYNC);
    gpu._ctx.flush(BL_CONTEXT_FLUSH_SYNC);

    ImageUtils::DiffStats st = ImageUtils::diff_stats(cpu.image(), gpu.image(), limit);
    if (!st.valid) {
      printf("  Cannot compare images (size / format): %s\n", info.id.data());
      return false;
    }
    if (st.max_diff <= limit)
      return true;

    mismatch_count++;
    printf("  Mismatch: %s (max_diff=%u pixels_over=%llu bbox=[%d,%d]-[%d,%d] worst=(%d,%d) cpu=0x%08X gpu=0x%08X)\n",
           info.id.data(), st.max_diff, (unsigned long long)st.over_count, st.min_x, st.min_y, st.max_x, st.max_y,
           st.worst_x, st.worst_y, st.worst_a, st.worst_b);

    std::string file;
    if (report_dir) {
      BLImage strip = ImageUtils::side_by_side_image(cpu.image(), gpu.image(), limit);
      file = std::string(report_dir) + "/" + info.id.data() + "-errormap.png";
      if (strip.is_empty() || strip.write_to_file(file.c_str()) != BL_SUCCESS)
        file.clear();
      else if (!options.quiet)
        printf("  Storing %s\n", file.c_str());
    }
    write_report(info.id.data(), info.name.data(), st, file.empty() ? nullptr : file.c_str());

    if (options.store_images) {
      store_image(ImageUtils::error_map_image(cpu.image(), gpu.image(), limit), info.id.data(), "errormap");
      store_image(cpu.image(), info.id.data(), cpu.prefix());
      store_image(gpu.image(), info.id.data(), gpu.prefix());
    }

    if (bisect)
      find_problem(command_id, info, cpu, gpu, limit);

    return false;
  }

  bool run_with_format(BLFormat format) {
    ContextTester cpu(test_cases, "cpu");
    ContextTester gpu(test_cases, "gpu");

    cpu.set_font_data(font_data);
    gpu.set_font_data(font_data);

    BLContextCreateInfo cpu_cci {};
    cpu_cci.flags = BL_CONTEXT_CREATE_FLAG_DISABLE_JIT;

    BLContextCreateInfo gpu_cci {};
    gpu_cci.flags = BL_CONTEXT_CREATE_FLAG_GPU_D3D12;

    BLResult r = cpu.init(int(options.width), int(options.height), format, cpu_cci);
    if (r != BL_SUCCESS) {
      printf("Failed to initialize the CPU context (format=%s, result=0x%08X)\n", StringUtils::format_to_string(format), r);
      return false;
    }

    r = gpu.init(int(options.width), int(options.height), format, gpu_cci);
    if (r != BL_SUCCESS) {
      printf("Skipping format %s: the D3D12 context failed to initialize (result=0x%08X)\n",
             StringUtils::format_to_string(format), r);
      return true;
    }

    if (flatten_tolerance > 0.0) {
      cpu._ctx.set_flatten_tolerance(flatten_tolerance);
      gpu._ctx.set_flatten_tolerance(flatten_tolerance);
    }

    TestInfo info;
    dispatch_runs([&](CommandId command_id, StyleId style_id, StyleOp style_op, CompOp comp_op, OpacityOp opacity_op) {
      info.name.assign_format("%-21s | fmt=%-7s| style=%s/%s | comp+op=%s/%s",
        StringUtils::command_id_to_string(command_id),
        StringUtils::format_to_string(format),
        StringUtils::style_id_to_string(style_id),
        StringUtils::style_op_to_string(style_op),
        StringUtils::comp_op_to_string(comp_op),
        StringUtils::opacity_op_to_string(opacity_op));

      info.id.assign_format("ctx-d3d12-%s-%s-%s-%s-%s-%s",
        StringUtils::format_to_string(format),
        StringUtils::command_id_to_string(command_id),
        StringUtils::style_id_to_string(style_id),
        StringUtils::style_op_to_string(style_op),
        StringUtils::comp_op_to_string(comp_op),
        StringUtils::opacity_op_to_string(opacity_op));

      // A random style may materialize a style the GPU context can't do: judge by the whole list.
      const char* reason = unsupported_reason(command_id, style_id);
      if (!reason && is_random_style(style_id))
        reason = "random (non-solid) style";
      if (reason) {
        skipped_count++;
        skip_reasons[reason]++;
        if (!options.quiet)
          printf("Skipping [%s] (%s not implemented)\n", info.name.data(), reason);
        return;
      }

      if (!options.quiet)
        printf("Running [%s]\n", info.name.data());

      cpu.set_options(comp_op, opacity_op, style_id, style_op);
      gpu.set_options(comp_op, opacity_op, style_id, style_op);

      if (run_case(command_id, info, cpu, gpu))
        passed_count++;
      else
        failed_count++;
    });

    cpu.reset();
    gpu.reset();
    return true;
  }

  int run(CmdLine cmd_line) {
    print_app_info("Blend2D D3D12 vs CPU Rendering Context Tester", cmd_line.has_arg("--quiet"));

    if (cmd_line.has_arg("--help"))
      return help();

    if (!parse_common_options(cmd_line))
      return 1;
    if (cmd_line.value_of("--max-diff", nullptr)) {
      fill_max_diff = stroke_max_diff = cmd_line.value_as_uint("--max-diff", fill_max_diff);
    }
    bisect = cmd_line.has_arg("--bisect");
    if (const char* tol = cmd_line.value_of("--tolerance", nullptr))
      flatten_tolerance = atof(tol);
    report_dir = cmd_line.value_of("--report", nullptr);

    if (report_dir) {
      _mkdir(report_dir);
      std::string p = std::string(report_dir) + "/report.txt";
      report_txt = fopen(p.c_str(), "w");
      p = std::string(report_dir) + "/report.csv";
      report_csv = fopen(p.c_str(), "w");
      if (report_csv)
        fprintf(report_csv, "id,max_diff,pixels_over,min_x,min_y,max_x,max_y,worst_x,worst_y,cpu,gpu,image\n");
      if (!report_txt || !report_csv)
        printf("Warning: cannot create report files in '%s'\n", report_dir);
    }

    for (BLFormat format : test_cases.format_ids) {
      if (!run_with_format(format))
        return 1;
    }

    if (report_txt) fclose(report_txt);
    if (report_csv) fclose(report_csv);

    printf("\nSummary (max-diff: fills=%u strokes=%u): %u passed, %u failed, %u skipped\n", fill_max_diff, stroke_max_diff, passed_count, failed_count, skipped_count);
    for (const auto& kv : skip_reasons)
      printf("  skipped (%s not implemented): %u\n", kv.first.c_str(), kv.second);

    if (failed_count) {
      printf("[FAILED] %u mismatching cases\n", failed_count);
      return 1;
    }
    if (!passed_count) {
      printf("[FAILED] no case was executed (no D3D12 device or everything skipped)\n");
      return 1;
    }
    printf("[PASSED] %u cases passed\n", passed_count);
    return 0;
  }
};

} // {ContextTests}

int main(int argc, char* argv[]) {
  BLRuntimeScope rt_scope;
  ContextTests::D3D12TestApp app;

  return app.run(CmdLine(argc, argv));
}
