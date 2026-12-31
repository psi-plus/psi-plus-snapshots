// Build a minimal CoreDNS binary with upstream DNS Push support.
package main

import (
	"github.com/coredns/coredns/core/dnsserver"
	"github.com/coredns/coredns/coremain"
	_ "github.com/coredns/coredns/plugin/bind"
	_ "github.com/coredns/coredns/plugin/hosts"
	_ "github.com/coredns/coredns/plugin/tls"
	_ "github.com/kentzo/coredns-dso"
)

func main() {
	dnsserver.Directives = []string{"bind", "tls", "dso", "hosts"}
	coremain.Run()
}
