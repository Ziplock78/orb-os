// One lock the ESP32 network library forgets.
//
// The first time anything looks up a host once the WiFi has an address, NetworkManager::hostByName()
// empties the DNS cache, from whichever task asked. Emptying it tells every lookup still waiting that it
// failed. When one of those is SNTP's, for its time server, SNTP asks for the next server there and then:
// a socket made without the network core's lock, which stops the Orb with "Required to lock TCPIP core
// functionality!". SNTP asks at a random moment in the five seconds after configTzTime(), and the weather
// is first fetched at five, so now and then an Orb restarted just after it was switched on.
//
// `-Wl,--wrap=dns_clear_cache` in platformio.ini sends every call of it here, whoever makes it.
#include <lwip/tcpip.h>

extern "C" {
void __real_dns_clear_cache(void);
void __wrap_dns_clear_cache(void) {
    const bool held = sys_thread_tcpip(LWIP_CORE_LOCK_QUERY_HOLDER);      // it is not a lock to take twice
    if (!held) LOCK_TCPIP_CORE();
    __real_dns_clear_cache();
    if (!held) UNLOCK_TCPIP_CORE();
}
}
