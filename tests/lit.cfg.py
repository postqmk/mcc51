import os
import lit.formats

config.name = "mcc51"
config.test_format = lit.formats.ShTest(execute_external=False)
config.suffixes = [".c", ".test"]
config.test_source_root = os.path.dirname(__file__)
config.test_exec_root = os.path.join(os.path.dirname(config.mcc51), "tests")
config.excludes = ["Inputs", "run.py", "check.py", "progen.py", "widths.py", "checked.py", "lit.cfg.py", "lit.site.cfg.py.in", "CMakeLists.txt"]
config.substitutions.append(("%mcc51", config.mcc51))
config.substitutions.append(("%opt", os.path.join(config.llvm_tools_dir, "opt")))
config.substitutions.append(("%dis", os.path.join(config.llvm_tools_dir, "llvm-dis")))
config.substitutions.append(("%tools", "--mcc51 %s --s51 %s" % (config.mcc51, config.s51)))
config.substitutions.append(("%src", config.mcc51_src))
config.environment["PATH"] = os.pathsep.join([config.llvm_tools_dir, config.environment.get("PATH", "")])

run = "python3 %s --mcc51 %s --sdcc %s --s51 %s -I %s" % (
    os.path.join(config.mcc51_src, "tests/exec/run.py"), config.mcc51, config.sdcc, config.s51,
    os.path.join(config.mcc51_src, "tests/exec"))
config.substitutions.append(("%run-sdcc", run + " --cc sdcc"))
config.substitutions.append(("%run -O0", run + " --cc mcc51 --link=--pipeline --link=globaldce"))
config.substitutions.append(("%run", run + " --cc mcc51"))
if config.s51:
    config.available_features.add("s51")
