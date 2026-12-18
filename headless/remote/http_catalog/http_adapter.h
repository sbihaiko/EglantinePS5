// SPDX-License-Identifier: GPL-3.0-or-later
// The http catalog adapter (#162): a catalog whose entry is the URL of a service that answers
// contract v1 over HTTP. GET <entry>/list gives the games as JSON; <entry>/cover?game=<id> and
// <entry>/fetch?game=<id>&file=<id> give bytes, and fetch asks for a range from its offset.
#pragma once

namespace Eden::Remote {

// Registers the http adapter under "http" (EDEN_CATALOG_HTTP_ADAPTER reads it at start).
void RegisterHttpCatalogAdapter();

} // namespace Eden::Remote
