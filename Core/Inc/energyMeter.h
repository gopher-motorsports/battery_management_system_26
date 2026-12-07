#ifndef INC_ENERGY_METER_H_
#define INC_ENERGY_METER_H_

/* ==================================================================== */
/* ============================= INCLUDES ============================= */
/* ==================================================================== */

#include <stdbool.h>
#include <stdint.h>
#include "main.h"
#include "updateCellMonitorTask.h"

/* ==================================================================== */
/* ============================= DEFINES ============================== */
/* ==================================================================== */

#define EM_TEMP_MSG_ID          0x60D
#define EM_TEMP_MSG_DLC         8
#define EM_TEMP_RAW_PER_DEGC    10.0f

#define EM_TEMP_MIN_PLAUSIBLE_C 1.0f
#define EM_TEMP_MAX_PLAUSIBLE_C CELL_TEMP_OUT_OF_RANGE

/* ==================================================================== */
/* ============================== STRUCTS ============================= */
/* ==================================================================== */

// Counters to check in the debugger
typedef struct
{
    uint32_t txCount;
    uint32_t txFailCount;
    uint32_t skippedInvalid;    // not sent because the data looked bad
    uint32_t lastTxTick;
    bool     lastDataValid;
} energyMeterDiag_S;

/* ==================================================================== */
/* ======================= EXTERNAL VARIABLES ========================= */
/* ==================================================================== */

extern energyMeterDiag_S energyMeterDiag;

/* ==================================================================== */
/* =================== GLOBAL FUNCTION DECLARATIONS =================== */
/* ==================================================================== */

void initEnergyMeter(CAN_HandleTypeDef* hcan);
void runEnergyMeter(const cellMonitorTaskData_S* cellData);

#endif /* INC_ENERGY_METER_H_ */