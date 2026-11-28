from time import perf_counter_ns

N = 16384
R = 16


def populated():
    mapping = {}
    for i in range(N):
        mapping[i] = i + 1
    return mapping


def report(name, elapsed, checksum):
    print(name, elapsed, checksum)


def main():
    checksum = 0
    start = perf_counter_ns()
    for _ in range(R):
        for i in range(N):
            checksum += len({})
    report("new_empty", perf_counter_ns() - start, checksum)

    checksum = 0
    start = perf_counter_ns()
    for _ in range(R):
        for i in range(N):
            checksum += len({i: i + 1})
    report("new_single", perf_counter_ns() - start, checksum)

    checksum = 0
    elapsed = 0
    for _ in range(R):
        start = perf_counter_ns()
        mapping = populated()
        elapsed += perf_counter_ns() - start
        checksum += len(mapping)
        del mapping
    report("insert", elapsed, checksum)

    mapping = populated()
    start = perf_counter_ns()
    for _ in range(R):
        for i in range(N):
            mapping[i] = i + 2
    elapsed = perf_counter_ns() - start
    report("overwrite", elapsed, sum(mapping.values()))

    mapping = populated()
    checksum = 0
    start = perf_counter_ns()
    for _ in range(R):
        for i in range(N):
            checksum += mapping[i]
    report("get_hit", perf_counter_ns() - start, checksum)

    checksum = 0
    start = perf_counter_ns()
    for _ in range(R):
        for i in range(N, 2 * N):
            if mapping.get(i) is None:
                checksum += 1
    report("get_miss", perf_counter_ns() - start, checksum)

    checksum = 0
    start = perf_counter_ns()
    for _ in range(R):
        for i in range(N):
            if i in mapping:
                checksum += 1
    report("has_hit", perf_counter_ns() - start, checksum)

    checksum = 0
    start = perf_counter_ns()
    for _ in range(R):
        for i in range(N, 2 * N):
            if i not in mapping:
                checksum += 1
    report("has_miss", perf_counter_ns() - start, checksum)

    checksum = 0
    elapsed = 0
    for _ in range(R):
        removing = populated()
        start = perf_counter_ns()
        for i in range(N):
            del removing[i]
        elapsed += perf_counter_ns() - start
        checksum += len(removing)
        del removing
    report("remove_hit", elapsed, checksum)

    start = perf_counter_ns()
    for _ in range(R):
        for i in range(N, 2 * N):
            mapping.pop(i, None)
    elapsed = perf_counter_ns() - start
    report("remove_miss", elapsed, len(mapping))

    checksum = 0
    start = perf_counter_ns()
    for _ in range(R):
        for value in mapping.values():
            checksum += value
    report("iter", perf_counter_ns() - start, checksum)

    checksum = 0
    elapsed = 0
    for _ in range(R):
        start = perf_counter_ns()
        items = list(mapping.keys())
        elapsed += perf_counter_ns() - start
        checksum += sum(items)
        del items
    report("keys", elapsed, checksum)

    checksum = 0
    elapsed = 0
    for _ in range(R):
        start = perf_counter_ns()
        items = list(mapping.values())
        elapsed += perf_counter_ns() - start
        checksum += sum(items)
        del items
    report("values", elapsed, checksum)

    left, right = populated(), populated()
    checksum = 0
    start = perf_counter_ns()
    for _ in range(R):
        if left == right:
            checksum += 1
    report("equal", perf_counter_ns() - start, checksum)


if __name__ == "__main__":
    main()
