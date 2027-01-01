// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "XiguaBasebandDataProfile.h"
// SM8475 IPA v5.1 APPS_WAN_CONS is pipe 23 (pipe 24 belongs to another client; matches PongModemClients.h & UniXNU_marble).
#undef QCOM_BASEBAND_MODEM_TX_ENDPOINT
#define QCOM_BASEBAND_MODEM_TX_ENDPOINT 23u
#define QCOM_BASEBAND_WDA_READBACK 1
#include "coachz_bb_data.h"
