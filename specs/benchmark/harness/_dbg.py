import importlib.util
import os
import sys

path = os.path.abspath(sys.argv[1])
spec = importlib.util.spec_from_file_location("refmod", path)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
print("functions:", len([n for n in vars(module) if n.startswith("solve_")]))
print("solvers:", len(module.SOLVERS))
print("task_of:", module.task_of(path))
if len(sys.argv) > 2:
    print(module.main(sys.argv[2:]))
