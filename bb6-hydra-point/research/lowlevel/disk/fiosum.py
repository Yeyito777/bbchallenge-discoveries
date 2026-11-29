# summarize one fio JSON result: name, aggregate read/write GB/s, cpu, read p99 latency
import json, sys
d = json.loads(sys.stdin.read()); j = d["jobs"][0]
r = j["read"]["bw_bytes"] / 1e9; w = j["write"]["bw_bytes"] / 1e9
p99 = j["read"]["clat_ns"]["percentile"].get("99.000000", 0) / 1e6 if j["read"]["io_bytes"] else 0
print(f"{sys.argv[1]:<44} read {r:6.2f} GB/s  write {w:6.2f} GB/s  usr {j['usr_cpu']:5.1f}% sys {j['sys_cpu']:5.1f}%  read p99 {p99:.1f} ms")
