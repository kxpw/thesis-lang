N = 5_000_000
MOD = 1_000_000_007


def workload():
    acc = 0
    i = 0
    while i < N:
        acc = (acc + i * 3 + 1) % MOD
        i += 1
    return acc


print(workload())
