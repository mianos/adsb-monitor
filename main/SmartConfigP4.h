#pragma once

// P4 only (see SmartConfigP4.cpp): writes the compiled-in Wi-Fi credentials into
// the driver's own store when it has none, so a board whose NVS claims it is
// already provisioned still joins the right network.
void smartconfig_p4_seed();
