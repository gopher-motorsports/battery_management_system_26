/* ==================================================================== */
/* ============================= INCLUDES ============================= */
/* ==================================================================== */

#include "updateCellMonitorTask.h"
#include "taskStatistics.h"
#include "alerts.h"
#include <stdio.h>
#include "GopherCAN.h"

/* ==================================================================== */
/* ============================= DEFINES ============================== */
/* ==================================================================== */

#define FORCE_BALANCING_ON      0

#define NUM_CELL_TEMP_ADCS      7
#define BOARD_TEMP_ADC_INDEX    7
#define REG_TEMP_ADC_INDEX      8

#define MAX_TEMP_JUMP_C   10.0f // max change between readings
#define TEMP_CLIMB_CONFIRM_C   5.0f // keeps rising = real heat

/* ==================================================================== */
/* ========================= LOCAL VARIABLES ========================== */
/* ==================================================================== */

CHAIN_INFO_S chainInfo;

static ADBMS_CellMonitorData cellMonitorData[NUM_CELL_MON];

static cellMonitorTaskData_S taskData;

cellMonitorTaskData_S publicCellMonitorTaskData;

// Temp ADCs with known hardware problems, indexed [cell monitor][temp ADC].
// Each ADC reads two cells through the mux, so both cells are ignored.
static const bool knownBadTempAdc[NUM_CELL_MON][NUM_CELL_TEMP_ADCS] =
{
    [5] = { [2] = true },
    [9] = { [0] = true, [1] = true, [3] = true },
};

typedef struct
{
    float lastGoodTemp;
    bool hasGoodTemp;
    bool waitingForClimb; // jumped up, check if it keeps rising
    float jumpTemp;
    bool trustedRising; // confirmed real fast heating 
} cellTempFilter_S;

static cellTempFilter_S cellTempFilter[NUM_CELL_MON][NUM_CELLS_PER_CELL_MONITOR];

/* ==================================================================== */
/* =================== LOCAL FUNCTION DECLARATIONS ==================== */
/* ==================================================================== */

static TRANSACTION_STATUS_E updateBalancingState(ADBMS_CellMonitorData* cellMonitorData, cellMonitorTaskData_S* taskData);

static void runCellMonitorAlertMonitor(cellMonitorTaskData_S* taskData);
static SENSOR_STATUS_E checkCellTemp(float cellTemp, cellTempFilter_S* filter);
static void updateCellTemps(ADBMS_CellMonitorData* cellMonitorData, cellMonitorTaskData_S* taskData);

/* ==================================================================== */
/* =================== LOCAL FUNCTION DEFINITIONS ===================== */
/* ==================================================================== */

static TRANSACTION_STATUS_E updateBalancingState(ADBMS_CellMonitorData* cellMonitorData, cellMonitorTaskData_S* taskData)
{
    TRANSACTION_STATUS_E status = TRANSACTION_SUCCESS;

    static float floor = MAX_CELL_VOLTAGE;

    if(taskData->balancingEnabled)
    {
        for(uint16_t i = 0; i < NUM_CELL_MON; i++)
        {
            float pwmDutyCycle = 100.0f;

            static uint32_t lastPwmUpdate = 0;
            // Update pwm every 10 sec based on die temp
            if(HAL_GetTick() - lastPwmUpdate > 10000)
            {
                // Only considered an update once each cell monitor duty cycle has been computed
                if(i == (NUM_CELL_MON - 1))
                {
                    lastPwmUpdate = HAL_GetTick();
                }
                pwmDutyCycle = lookup(taskData->cellMonitor[i].dieTemp, &dischargePwmTable);
            }
            
            for(uint16_t j = 0; j < NUM_CELLS_PER_CELL_MONITOR; j++)
            {
                if(taskData->cellMonitor[i].cellVoltage[j] > (floor + 0.010))
                {
                    cellMonitorData[i].dischargePWM[j] = pwmDutyCycle;
                }
                else
                {
                    cellMonitorData[i].dischargePWM[j] = 0.0f;
                }
            }

            cellMonitorData[i].configGroupB.dischargeTimeoutMinutes = 1;
        }      

        static uint32_t lastBalancingUpdate = 0;

        if((HAL_GetTick() - lastBalancingUpdate) > 1000)
        {
            lastBalancingUpdate = HAL_GetTick();

            status = updateCellBalancing(&chainInfo, cellMonitorData);
        }
    }
    else
    {
        if(taskData->minCellVoltage > MIN_CELL_FAULT_VOLTAGE)
        {
            floor = taskData->minCellVoltage + 0.001f;
        }

        for(uint16_t i = 0; i < NUM_CELL_MON; i++)
        {
            cellMonitorData[i].configGroupB.dischargeTimeoutMinutes = 0;
        }
    }

    // Only enable balancing if all cell voltages are good
    // (The first time this code runs the chain will be initialized, but no adcs will be read yet.)
    // TODO: Maybe it makes more sense to use alerts code for this
    static bool allVoltageSensorStatusGood = false;

    for(uint16_t i = 0; i < NUM_CELL_MON; i++)
    {
        if(taskData->cellMonitor[i].numBadCellVoltage == 0)
        {
            allVoltageSensorStatusGood = true;   
        }
        else
        {
            allVoltageSensorStatusGood = false;
        }
    }

    if(allVoltageSensorStatusGood)
    {
        taskData->balancingEnabled = (FORCE_BALANCING_ON || forceEnableBalancing_state.data);
    }

    return status;
}

static void runCellMonitorAlertMonitor(cellMonitorTaskData_S* taskData)
{
    // Accumulate alert statuses
    bool responseStatus[NUM_ALERT_RESPONSES] = {false};

    uint32_t numAlertsSet = 0;

    for(uint32_t i = 0; i < NUM_CELL_MONITOR_ALERTS; i++)
    {
        Alert_S* alert = cellMonitorAlerts[i];

        // Check alert condition and run alert monitor
        alert->alertConditionPresent = cellMonitorAlertConditionArray[i](taskData);
        runAlertMonitor(alert);

        // Get alert status and set response
        const AlertStatus_E alertStatus = getAlertStatus(alert);
        if((alertStatus == ALERT_SET) || (alertStatus == ALERT_LATCHED))
        {
            // Iterate through all alert responses and set them
            for (uint32_t j = 0; j < alert->numAlertResponse; j++)
            {
                const AlertResponse_E response = alert->alertResponse[j];
                // Set the alert response to active
                responseStatus[response] = true;
            }

            numAlertsSet++;

            // Bit encoding for GopherCAN
            uint8_t bitIndex = alert->gcanAlertEncode;
            taskData->cellMonitorGcanAlerts |= (1U << bitIndex);
        }
        else 
        {
            // Bit encoding for GopherCAN
            uint8_t bitIndex = alert->gcanAlertEncode;
            taskData->cellMonitorGcanAlerts &= ~(1U << bitIndex);
        }
    }
    bmsFaultByTask.cellMonitorBmsFault = responseStatus[BMS_FAULT];
    setBmsFault();
}

static SENSOR_STATUS_E checkCellTemp(float cellTemp, cellTempFilter_S* filter)
{
    // Disconnected or shorted
    if(cellTemp > CELL_TEMP_OUT_OF_RANGE)
    {
        filter->waitingForClimb = false;
        filter->trustedRising = false;
        return BAD;
    }

    // First reading, nothing to compare yet
    if(!filter->hasGoodTemp)
    {
        filter->lastGoodTemp = cellTemp;
        filter->hasGoodTemp = true;
        return GOOD;
    }

    // Compare to last GOOD reading so a sensor stuck at a bad value always stays bad
    float change = cellTemp - filter->lastGoodTemp;

    if(fabsf(change) <= MAX_TEMP_JUMP_C)
    {
        filter->lastGoodTemp = cellTemp;
        filter->waitingForClimb = false;
        filter->trustedRising = false;
        return GOOD;
    }

    if((change > 0.0f) && filter->trustedRising)
    {
        filter->lastGoodTemp = cellTemp;
        return GOOD;
    }

    // Glitches stay put, real overheating keeps rising
    if((change > 0.0f) && filter->waitingForClimb && (cellTemp > (filter->jumpTemp + TEMP_CLIMB_CONFIRM_C)))
    {
        filter->lastGoodTemp = cellTemp;
        filter->waitingForClimb = false;
        filter->trustedRising = true;
        return GOOD;
    }

    // Big jump, don't trust it
    if((change > 0.0f) && !filter->waitingForClimb)
    {
        filter->waitingForClimb = true;
        filter->jumpTemp = cellTemp;
    }
    filter->trustedRising = false;
    return BAD;
}

static void updateCellTemps(ADBMS_CellMonitorData* cellMonitorData, cellMonitorTaskData_S* taskData)
{
    for(uint32_t i = 0; i < NUM_CELL_MON; i++)
    {
        // Mux picks which half of the cells gets read this cycle
        uint32_t cellOffset = cellMonitorData[i].configGroupA.gpo10State;

        for(uint32_t j = 0; j < NUM_CELL_TEMP_ADCS; j++)
        {
            uint32_t cell = (j * 2) + cellOffset;

            float cellTemp = lookup(cellMonitorData[i].auxVoltage[j], &cellTempTable);
            taskData->cellMonitor[i].cellTemp[cell] = cellTemp;

            if(knownBadTempAdc[i][j])
            {
                taskData->cellMonitor[i].cellTempStatus[cell] = BAD;
            }
            else
            {
                taskData->cellMonitor[i].cellTempStatus[cell] = checkCellTemp(cellTemp, &cellTempFilter[i][cell]);
            }
        }

        float boardTemp = lookup(cellMonitorData[i].auxVoltage[BOARD_TEMP_ADC_INDEX], &cellTempTable);
        if(cellMonitorData[i].configGroupA.gpo10State == 0)
        {
            taskData->cellMonitor[i].boardTemp1 = boardTemp;
            taskData->cellMonitor[i].boardTemp1Status = GOOD;
        }
        else if(cellMonitorData[i].configGroupA.gpo10State == 1)
        {
            taskData->cellMonitor[i].boardTemp2 = boardTemp;
            taskData->cellMonitor[i].boardTemp2Status = GOOD;
        }

        taskData->cellMonitor[i].regTemp = lookup(cellMonitorData[i].auxVoltage[REG_TEMP_ADC_INDEX], &cellTempTable);
        taskData->cellMonitor[i].regTempStatus = GOOD;

        taskData->cellMonitor[i].dieTemp = cellMonitorData[i].statusGroupA.dieTemp;
        taskData->cellMonitor[i].dieTempStatus = GOOD;
    }
}

/* ==================================================================== */
/* =================== GLOBAL FUNCTION DEFINITIONS ==================== */
/* ==================================================================== */

void initUpdateCellMonitorTask()
{
    // Set both CS high upon start up
    HAL_GPIO_WritePin(PORTA_CS_GPIO_Port, PORTA_CS_Pin, GPIO_PIN_SET);
    HAL_GPIO_WritePin(PORTB_CS_GPIO_Port, PORTB_CS_Pin, GPIO_PIN_SET);

    // Disable balancing until we have the first minCellVoltage reading to set the floor
    taskData.balancingEnabled = 0;

}

void runUpdateCellMonitorTask()
{
    TRANSACTION_STATUS_E telemetryStatus = updateCellTelemetry(&chainInfo, cellMonitorData);

    if(telemetryStatus == TRANSACTION_CHAIN_BREAK_ERROR)
    {
        Debug("Chain Break!\n");
    }
    else if(telemetryStatus == TRANSACTION_SPI_ERROR)
    {
        Debug("SPI Failure!\n");
    }
    else if(telemetryStatus == TRANSACTION_POR_ERROR)
    {
        Debug("Failed to correct power on reset error!\n");
    }
    else if(telemetryStatus == TRANSACTION_COMMAND_COUNTER_ERROR)
    {
        Debug("Persistent Command Counter Error!\n");
    }

    if((telemetryStatus == TRANSACTION_SUCCESS) || (telemetryStatus == TRANSACTION_CHAIN_BREAK_ERROR))
    {
        // Filter and assign all voltages to task data struct
        for(uint32_t i = 0; i < NUM_CELL_MON; i++)
        {
            for(uint32_t j = 0; j < NUM_CELLS_PER_CELL_MONITOR; j++)
            {
                taskData.cellMonitor[i].cellVoltage[j] = cellMonitorData[i].cellVoltage[j];

                // TODO: Could also add check for battery current to limit bounds more
                if((taskData.cellMonitor[i].cellVoltage[j] > MAX_CELL_VOLTAGE_LIMIT) || (taskData.cellMonitor[i].cellVoltage[j] < MIN_CELL_VOLTAGE_LIMIT))
                {
                    taskData.cellMonitor[i].cellVoltageStatus[j] = BAD;
                }
                else
                {
                    taskData.cellMonitor[i].cellVoltageStatus[j] = GOOD;
                }
            }
        }
        
        if(cellTelemetryAdcsRead())
        {
            updateCellTemps(cellMonitorData, &taskData);
        }
        updateBatteryStatistics(&taskData);
    }

    telemetryStatus = updateBalancingState(cellMonitorData, &taskData);

    if(telemetryStatus == TRANSACTION_CHAIN_BREAK_ERROR)
    {
        Debug("Chain Break!\n");
    }
    else if(telemetryStatus == TRANSACTION_SPI_ERROR)
    {
        Debug("SPI Failure!\n");
    }
    else if(telemetryStatus == TRANSACTION_POR_ERROR)
    {
        Debug("Failed to correct power on reset error!\n");
    }
    else if(telemetryStatus == TRANSACTION_COMMAND_COUNTER_ERROR)
    {
        Debug("Persistent Command Counter Error!\n");
    }

    // Update cell monitor status
    if(chainInfo.chainStatus == MULTIPLE_CHAIN_BREAK)
    {
        uint32_t numCellMonitorA = chainInfo.availableDevices[PORTA];
        uint32_t numCellMonitorB = chainInfo.availableDevices[PORTB];

        for(uint32_t i = 0; i < NUM_CELL_MON; i++)
        {
            if((i < numCellMonitorA) || (i >= (NUM_CELL_MON - numCellMonitorB)))
            {
                taskData.cellMonitorStatus[i] = GOOD;
            }
            else
            {
                taskData.cellMonitorStatus[i] = BAD;
            }
        }
    }
    else
    {
        for(uint32_t i = 0; i < NUM_CELL_MON; i++)
        {
            taskData.cellMonitorStatus[i] = GOOD;
        }
    }

    // Regardless of whether or not chain initialized, run alert monitor
    runCellMonitorAlertMonitor(&taskData);

    // Copy task data to public struct
    vTaskSuspendAll();
    publicCellMonitorTaskData = taskData;
    xTaskResumeAll();

}
