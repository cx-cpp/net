// Closed-loop echo load generator that prints one JSON line.
package main

import (
	"encoding/json"
	"flag"
	"io"
	"net"
	"os"
	"slices"
	"sync"
	"time"
)

func main() {
	addr := flag.String("addr", "", "server address")
	conns := flag.Int("c", 64, "connections")
	duration := flag.Duration("d", 10*time.Second, "duration")
	size := flag.Int("size", 64, "message bytes")
	flag.Parse()

	var mu sync.Mutex
	var all []int32
	var means []float64
	var errors int
	var wg sync.WaitGroup
	start := time.Now()
	end := start.Add(*duration)
	for range *conns {
		wg.Add(1)
		go func() {
			defer wg.Done()
			var local []int32
			conn, err := net.Dial("tcp", *addr)
			if err == nil {
				defer conn.Close()
				conn.SetDeadline(end.Add(5 * time.Second))
				out, in := make([]byte, *size), make([]byte, *size)
				for time.Now().Before(end) {
					sent := time.Now()
					if _, err = conn.Write(out); err != nil { break }
					if _, err = io.ReadFull(conn, in); err != nil { break }
					local = append(local, int32(time.Since(sent).Microseconds()))
				}
			}
			mu.Lock()
			defer mu.Unlock()
			all = append(all, local...)
			if len(local) > 0 {
				sum := 0.0
				for _, v := range local { sum += float64(v) }
				means = append(means, sum/float64(len(local)))
			}
			if err != nil { errors++ }
		}()
	}
	wg.Wait()
	elapsed := time.Since(start).Seconds()
	slices.Sort(all)
	pick := func(p int) int32 {
		if len(all) == 0 { return 0 }
		return all[(len(all)-1)*p/100]
	}
	slices.Sort(means)
	spread := func(i int) float64 {
		if len(means) == 0 { return 0 }
		return means[i]
	}
	pickf := func(f float64) int32 {
		if len(all) == 0 { return 0 }
		return all[int(float64(len(all)-1)*f)]
	}
	json.NewEncoder(os.Stdout).Encode(map[string]any{"rps": float64(len(all)) / elapsed, "p50_us": pick(50), "p99_us": pick(99), "errors": errors,
		"p90_us": pick(90), "p999_us": pickf(0.999), "max_us": pickf(1), "conn_mean_min_us": spread(0), "conn_mean_max_us": spread(len(means) - 1)})
}
