/* ==================================================================== */
/* ============================= INCLUDES ============================= */
/* ==================================================================== */

#include "updateCellMonitorTask.h"
#include "packData.h"
#include "lookupTable.h"
#include "taskStatistics.h"
#include "debug.h"
// #include "alerts.h"
#include <stdio.h>
// #include "GopherCAN.h"

/* ==================================================================== */
/* ============================= DEFINES ============================== */
/* ==================================================================== */

#define FORCE_BALANCING_ON      0

#define NUM_CELL_TEMP_ADCS      7
#define BOARD_TEMP_ADC_INDEX    7
#define REG_TEMP_ADC_INDEX      8

#define ALLOWED_TEMP_VARIATION_C   20.0f

/* ==================================================================== */
/* ========================= LOCAL VARIABLES ========================== */
/* ==================================================================== */

CHAIN_INFO_S chainInfo;

static ADBMS_CellMonitorData cellMonitorData[NUM_CELL_MON];

static cellMonitorTaskData_S taskData;

cellMonitorTaskData_S publicCellMonitorTaskData;

/* ==================================================================== */
/* =================== LOCAL FUNCTION DECLARATIONS ==================== */
/* ==================================================================== */

static TRANSACTION_STATUS_E updateBalancingState(ADBMS_CellMonitorData* cellMonitorData, cellMonitorTaskData_S* taskData);

// static void runCellMonitorAlertMonitor(cellMonitorTaskData_S* taskData);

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
            taskData->pwmDutyCycle = 100.0f;
            // TODO: Update pwm every 10 sec based on die temp
            taskData->pwmDutyCycle = lookup(taskData->cellMonitor[i].dieTemp, &dischargePwmTable);
            
            for(uint16_t j = 0; j < NUM_CELLS_PER_CELL_MONITOR; j++)
            {
                if(taskData->cellMonitor[i].cellVoltage[j] > (floor + 0.010))
                {
                    cellMonitorData[i].dischargePWM[j] = taskData->pwmDutyCycle;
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
            floor = taskData->minCellVoltage;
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
        // taskData->balancingEnabled = (HAL_GetTick() > 5000);
        taskData->balancingEnabled = 0;
    }

    return status;
}

// static void runCellMonitorAlertMonitor(cellMonitorTaskData_S* taskData)
// {
//     // Accumulate alert statuses
//     bool responseStatus[NUM_ALERT_RESPONSES] = {false};

//     uint32_t numAlertsSet = 0;

//     for(uint32_t i = 0; i < NUM_CELL_MONITOR_ALERTS; i++)
//     {
//         Alert_S* alert = cellMonitorAlerts[i];

//         // Check alert condition and run alert monitor
//         alert->alertConditionPresent = cellMonitorAlertConditionArray[i](taskData);
//         runAlertMonitor(alert);

//         // Get alert status and set response
//         const AlertStatus_E alertStatus = getAlertStatus(alert);
//         if((alertStatus == ALERT_SET) || (alertStatus == ALERT_LATCHED))
//         {
//             // Iterate through all alert responses and set them
//             for (uint32_t j = 0; j < alert->numAlertResponse; j++)
//             {
//                 const AlertResponse_E response = alert->alertResponse[j];
//                 // Set the alert response to active
//                 responseStatus[response] = true;
//             }

//             numAlertsSet++;

//             // Bit encoding for GopherCAN
//             uint8_t bitIndex = alert->gcanAlertEncode;
//             taskData->cellMonitorGcanAlerts |= (1U << bitIndex);
//         }
//         else 
//         {
//             // Bit encoding for GopherCAN
//             uint8_t bitIndex = alert->gcanAlertEncode;
//             taskData->cellMonitorGcanAlerts &= ~(1U << bitIndex);
//         }
//     }
//     bmsFaultByTask.cellMonitorBmsFault = responseStatus[BMS_FAULT];
//     setBmsFault();
// }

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
                taskData.cellMonitor[i].cellVoltageStatus[j] = GOOD;
            }
        }

        // updateBatteryStatistics(&taskData);
    }

    // Regardless of whether or not chain initialized, run alert monitor
    // runCellMonitorAlertMonitor(&taskData);

    // Copy task data to public struct
    vTaskSuspendAll();
    publicCellMonitorTaskData = taskData;
    xTaskResumeAll();

}
