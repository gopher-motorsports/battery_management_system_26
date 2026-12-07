/* ==================================================================== */
/* ============================= INCLUDES ============================= */
/* ==================================================================== */

#include "energyMeter.h"

/* ==================================================================== */
/* ========================= LOCAL VARIABLES ========================== */
/* ==================================================================== */

static CAN_HandleTypeDef* emCan = NULL;

energyMeterDiag_S energyMeterDiag = {0};

/* ==================================================================== */
/* =================== LOCAL FUNCTION DEFINITIONS ===================== */
/* ==================================================================== */

static uint16_t encodeTemp(float degC)
{
    if(degC < 0.0f)    { degC = 0.0f; }     // signal is unsigned
    if(degC > 6553.5f) { degC = 6553.5f; }  // max that fits in 16 bits
    return (uint16_t)((degC * EM_TEMP_RAW_PER_DEGC) + 0.5f);
}

static void writeUint16LittleEndian(uint8_t* buf, uint16_t val)
{
    buf[0] = (uint8_t)(val & 0xFF);
    buf[1] = (uint8_t)(val >> 8);
}

static bool packTempStatsValid(const cellMonitorTaskData_S* data)
{
    // If every sensor is BAD, the stats are just old leftover values
    uint32_t totalCells = NUM_CELL_MON * NUM_CELLS_PER_CELL_MONITOR;
    uint32_t totalBad = 0;
    for(uint32_t i = 0; i < NUM_CELL_MON; i++)
    {
        totalBad += data->cellMonitor[i].numBadCellTemp;
    }
    if(totalBad >= totalCells) { return false; }

    float maxT = data->maxCellTemp;
    float minT = data->minCellTemp;
    float avgT = data->avgCellTemp;

    if((minT < EM_TEMP_MIN_PLAUSIBLE_C) || (maxT > EM_TEMP_MAX_PLAUSIBLE_C)) { return false; }
    if(minT > maxT)                    { return false; }
    if((avgT < minT) || (avgT > maxT)) { return false; }

    return true;
}

static bool sendTempMessage(const cellMonitorTaskData_S* data)
{
    uint8_t payload[EM_TEMP_MSG_DLC] = {0};

    // Bytes 0-1 max, 2-3 min, 4-5 avg, 6-7 unused
    writeUint16LittleEndian(&payload[0], encodeTemp(data->maxCellTemp));
    writeUint16LittleEndian(&payload[2], encodeTemp(data->minCellTemp));
    writeUint16LittleEndian(&payload[4], encodeTemp(data->avgCellTemp));

    CAN_TxHeaderTypeDef header = {0};
    header.StdId = EM_TEMP_MSG_ID;
    header.IDE   = CAN_ID_STD;
    header.RTR   = CAN_RTR_DATA;
    header.DLC   = EM_TEMP_MSG_DLC;
    header.TransmitGlobalTime = DISABLE;

    uint32_t mailbox;
    if(HAL_CAN_GetTxMailboxesFreeLevel(emCan) == 0) { return false; }
    return (HAL_CAN_AddTxMessage(emCan, &header, payload, &mailbox) == HAL_OK);
}

/* ==================================================================== */
/* =================== GLOBAL FUNCTION DEFINITIONS ==================== */
/* ==================================================================== */

void initEnergyMeter(CAN_HandleTypeDef* hcan)
{
    emCan = hcan;
    energyMeterDiag = (energyMeterDiag_S){0};
}

void runEnergyMeter(const cellMonitorTaskData_S* cellData)
{
    if((emCan == NULL) || (cellData == NULL)) { return; }

    // Don't send bad temps
    energyMeterDiag.lastDataValid = packTempStatsValid(cellData);
    if(!energyMeterDiag.lastDataValid)
    {
        energyMeterDiag.skippedInvalid++;
        return;
    }

    if(sendTempMessage(cellData))
    {
        energyMeterDiag.txCount++;
        energyMeterDiag.lastTxTick = HAL_GetTick();
    }
    else
    {
        energyMeterDiag.txFailCount++;
    }
}