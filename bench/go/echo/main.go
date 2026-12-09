package main

import (
	"net"
	"os"
)

func main() {
	listener, err := net.Listen("tcp", "127.0.0.1:"+os.Args[1])
	if err != nil { panic(err) }
	for {
		conn, err := listener.Accept()
		if err != nil { panic(err) }
		go func() {
			defer conn.Close()
			buffer := make([]byte, 4096)
			for {
				n, err := conn.Read(buffer)
				if err != nil { return }
				if _, err := conn.Write(buffer[:n]); err != nil { return }
			}
		}()
	}
}
