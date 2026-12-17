package main

import (
	"flag"
	"fmt"
	"log"

	"keychain/internal/devcert"
)

func main() {
	outDir := flag.String("out", "certs", "directory for generated development certificates")
	flag.Parse()

	paths, err := devcert.Generate(*outDir)
	if err != nil {
		log.Fatalf("generate development certificates: %v", err)
	}
	fmt.Printf("CA certificate:   %s\n", paths.CAFile)
	fmt.Printf("Server cert:      %s\n", paths.CertFile)
	fmt.Printf("Server key:       %s\n", paths.KeyFile)
	fmt.Println("SANs: relay.local, localhost, 127.0.0.1, ::1")
	fmt.Println("These certificates are for local development only.")
}
