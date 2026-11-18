import os

path = os.path.join("F:\\wt", "3.5", "specs", "benchmark", "reference", "python", "wc-lines", "main.py")
g = {"__name__": "notmain", "__file__": path}
exec(compile(open(path, encoding="utf-8").read(), "main.py", "exec"), g)
main = g["main"]
solvers = g["SOLVERS"]
task_of = g["task_of"]
read_text = g["read_text"]
MULTI = g["MULTI_STEP"]
run_multi = g["run_multi_step"]


def traced(argv):
    task = os.environ.get("BENCH_TASK") or task_of(__file__)
    print("task=", repr(task), "in=", task in solvers, "MULTI=", task == MULTI)
    data = read_text()
    print("data=", repr(data[:20]))
    solver = solvers.get(task)
    print("solver", solver)
    if solver is None:
        return "NONE"
    return solver(argv, data)


print("via traced:", traced([]))
print("via main:", main([]))
