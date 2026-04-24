/******************************************************************************
 * File Name:   main.c
 *
 * Description: Example of how to use the PACSS ADC with Deep sleep.
 *              This demonstrates how to configure the device to periodically
 *              wake up, make a measurement, and go to DEEPSLEEP.
 *
 * Related Document: See README.md
 *
 ******************************************************************************
 * (c) 2026, Infineon Technologies AG, or an affiliate of Infineon
 * Technologies AG. All rights reserved.
 * This software, associated documentation and materials ("Software") is
 * owned by Infineon Technologies AG or one of its affiliates ("Infineon")
 * and is protected by and subject to worldwide patent protection, worldwide
 * copyright laws, and international treaty provisions. Therefore, you may use
 * this Software only as provided in the license agreement accompanying the
 * software package from which you obtained this Software. If no license
 * agreement applies, then any use, reproduction, modification, translation, or
 * compilation of this Software is prohibited without the express written
 * permission of Infineon.
 *
 * Disclaimer: UNLESS OTHERWISE EXPRESSLY AGREED WITH INFINEON, THIS SOFTWARE
 * IS PROVIDED AS-IS, WITH NO WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING, BUT NOT LIMITED TO, ALL WARRANTIES OF NON-INFRINGEMENT OF
 * THIRD-PARTY RIGHTS AND IMPLIED WARRANTIES SUCH AS WARRANTIES OF FITNESS FOR A
 * SPECIFIC USE/PURPOSE OR MERCHANTABILITY.
 * Infineon reserves the right to make changes to the Software without notice.
 * You are responsible for properly designing, programming, and testing the
 * functionality and safety of your intended application of the Software, as
 * well as complying with any legal requirements related to its use. Infineon
 * does not guarantee that the Software will be free from intrusion, data theft
 * or loss, or other breaches ("Security Breaches"), and Infineon shall have
 * no liability arising out of any Security Breaches. Unless otherwise
 * explicitly approved by Infineon, the Software may not be used in any
 * application where a failure of the Product or any consequences of the use
 * thereof can reasonably be expected to result in personal injury.
 *****************************************************************************/

/******************************************************************************
 * Include header files
 *****************************************************************************/
#include "cy_pdl.h"
#include "cybsp.h"
#include "cy_retarget_io.h"
#include <stdio.h>
#include <string.h>
#include <math.h>

/******************************************************************************
 * Macros
 *****************************************************************************/
/* 25 degrees Celsius as room temperature represented in 12.20 fixed point */
#define ROOM_TEMPERATURE        (0x01900000)

/* VREFH is HPBGR = 1.2 [V]
 * Please measure VREFH by ADC if more precise value is needed
 */
#define VREFH_VOLTAGE           (1.2F)

/* Shunt resistance on the evaluation kit is 4.02 [Ohm] */
#define SHUNT_RESISTANCE        (4.02F)

/* Number of samples to take in active mode */
#define SAMPLE_5_CYCLE          (5u)

/* HPBGR settle delay in microseconds */
#define HPBGR_SETTLE_DELAY_US   (1000u)

/* AAF settle delay in microseconds */
#define AAF_SETTLE_DELAY_US     (60u)

/******************************************************************************
 * Global Variables
 *****************************************************************************/
/* ADC data valid flag */
static volatile bool g_currentDataValid = false;

/* DCHAN interrupt configuration structure */
cy_stc_sysint_t dchan0IntrConfig =
{
    .intrSrc = (IRQn_Type)pacss_interrupts_dch_0_IRQn,
    .intrPriority = 2u,
};

/* WDT interrupt configuration structure */
cy_stc_sysint_t wdtIntrConfig =
{
    .intrSrc = (IRQn_Type)srss_wdt_irq_IRQn,
    .intrPriority = 1u,
};

/******************************************************************************
 * Function Prototypes
 *****************************************************************************/
static void Init_UART_For_Debug();
static void Arrange_Deepsleep_Mode(void);
static void Arrange_Active_Mode(void);
static void Process_Wakeup_Sequence(void);
static void Dchan0_ISR(void);
static void Wdt_ISR(void);
static void Enable_DSADC_Data_Valid_Intr(void);
static void Enable_WDT_Periodic_Intr(void);
static void Calibrate_Gain_Level_All(uint32_t onDieTemp);
static void Settle_FIR_filter(void);
static void Get_Current_Result(float *acquiredVoltage, float *current);

/******************************************************************************
 * Function Definitions
 *****************************************************************************/

/******************************************************************************
 * Function Name: main
 ******************************************************************************
 * Summary:
 *  Main function for DSADC Deep Sleep example.
 *  Demonstrates how to configure the device to periodically wake up, make a
 *  measurement, and go to DEEPSLEEP.
 *
 * Parameters:
 *  none
 *
 * Return:
 *  int
 *
 *****************************************************************************/
int main(void)
{
    cy_rslt_t result;

    float millivoltsAcrossShunt = 0.0F;
    float shuntResistorCurrent = 0.0F;

    /* Enable global interrupts */
    __enable_irq();

    /* Initialize the device and board peripherals */
    result = cybsp_init();
    if(result != CY_RSLT_SUCCESS)
    {
        CY_ASSERT(0);
    }

    /* Init UART for retarget-io to show ADC results on terminal */
    Init_UART_For_Debug();

    /* Enable data valid interrupt as a proper conversion complete indication */
    Enable_DSADC_Data_Valid_Intr();

    /* Calibrate gain levels based on room temperature */
    Calibrate_Gain_Level_All(ROOM_TEMPERATURE);

    /* Enable Watchdog Timer interrupt to wakeup from DEEPSLEEP for each 1 sec */
    Enable_WDT_Periodic_Intr();

    for(;;)
    {
        /* ACTIVE mode - get 5 samples */
        printf("\r\nACTIVE mode\r\n");

        /* Configure PACSS for continuous measurement in Active mode */
        Arrange_Active_Mode();

        for(uint8_t i = 0u; i < SAMPLE_5_CYCLE; i++)
        {
            /* Block until data is valid */
            while(false == g_currentDataValid);

            g_currentDataValid = false;

            /* Get the shunt voltage and calculate the current across shunt */
            Get_Current_Result(&millivoltsAcrossShunt, &shuntResistorCurrent);
            printf("%d. Input voltage: %.2f [mV]", i + 1u, millivoltsAcrossShunt);
            printf("    Current value: %.2f [mA]\r\n", shuntResistorCurrent);
        }

        /* DEEPSLEEP mode - get 5 samples */
        printf("\r\nDEEPSLEEP mode\r\n");

        for(uint8_t i = 0u; i < SAMPLE_5_CYCLE; i++)
        {
            /* Wait until UART finishes transmission before entering DEEPSLEEP */
            while(false == Cy_SCB_IsTxComplete(CYBSP_UART_HW));

            /* Configure PACSS for being DEEPSLEEP ready */
            Arrange_Deepsleep_Mode();

            /* Will wait here for the Watchdog Interrupt to wake from DEEPSLEEP */
            Cy_SysPm_CpuEnterDeepSleep();

            /* Process wakeup sequencing requirement described in
             * "Startup timing requirements" in Architecture Reference Manual
             */
            Process_Wakeup_Sequence();

            /* Block until data is valid */
            while(false == g_currentDataValid);

            g_currentDataValid = false;

            /* Get the shunt voltage and calculate the current across shunt */
            Get_Current_Result(&millivoltsAcrossShunt, &shuntResistorCurrent);
            printf("%d. Input voltage: %.2f [mV]", i + 1u, millivoltsAcrossShunt);
            printf("    Current value: %.2f [mA]\r\n", shuntResistorCurrent);
        }
    }
}

/******************************************************************************
 * Function Name: Init_UART_For_Debug
 ******************************************************************************
 * Summary:
 *  Initialize the UART peripheral for retarget-io.
 *
 * Parameters:
 *  none
 *
 * Return:
 *  none
 *
 *****************************************************************************/
static void Init_UART_For_Debug()
{
    cy_stc_scb_uart_context_t uartContext;
    Cy_SCB_UART_Init(CYBSP_UART_HW, &CYBSP_UART_config, &uartContext);
    Cy_SCB_UART_Enable(CYBSP_UART_HW);
    cy_retarget_io_init(CYBSP_UART_HW);
}

/******************************************************************************
 * Function Name: Arrange_Deepsleep_Mode
 ******************************************************************************
 * Summary:
 *  Configure the DSADC for DEEPSLEEP mode.
 *  Disables AGC and ACHAN0, enables low power mode so that the PACSS
 *  can operate during DEEPSLEEP.
 *
 * Parameters:
 *  none
 *
 * Return:
 *  none
 *
 *****************************************************************************/
static void Arrange_Deepsleep_Mode(void)
{
    /* Disable sequencer */
    Cy_DSADC_DisableSequencer(PACSS_MMIO);

    /* Configure channel for DEEPSLEEP */
    Cy_DSADC_AgcDisable(PACSS_MMIO);
    Cy_DSADC_DisableAchan(PACSS_ACHAN0);
    Cy_DSADC_EnableLowPowerMode(PACSS_MMIO);
    Cy_DSADC_EnableSequencer(PACSS_MMIO);

    /* Clear the Data Valid flag - the data is no longer valid after a
       configuration change */
    g_currentDataValid = false;
}

/******************************************************************************
 * Function Name: Arrange_Active_Mode
 ******************************************************************************
 * Summary:
 *  Configure the DSADC for Active mode.
 *  Enables ACHAN0 and AGC, disables low power mode, starts continuous
 *  conversion and settles FIR filter.
 *
 * Parameters:
 *  none
 *
 * Return:
 *  none
 *
 *****************************************************************************/
static void Arrange_Active_Mode(void)
{
    /* Disable sequencer */
    Cy_DSADC_DisableSequencer(PACSS_MMIO);

    /* Configure Current channel for Active */
    Cy_DSADC_EnableAchan(PACSS_ACHAN0);
    Cy_DSADC_AgcEnable(PACSS_MMIO);
    Cy_DSADC_DisableLowPowerMode(PACSS_MMIO);
    Cy_DSADC_EnableSequencer(PACSS_MMIO);

    /* Clear the Data Valid flag - the data is no longer valid after a
     * configuration change */
    g_currentDataValid = false;

    /* Start conversion for current measurement */
    Cy_DSADC_StartConversionAchan(PACSS_ACHAN0);

    /* Ignore ADC result until Finite Impulse Response (FIR) filters are settled */
    Settle_FIR_filter();
}

/******************************************************************************
 * Function Name: Process_Wakeup_Sequence
 ******************************************************************************
 * Summary:
 *  Process the DSADC sequencing requirement after waking up from DEEPSLEEP.
 *  Waits for HPBGR and AAF to settle, then starts a new conversion.
 *
 * Parameters:
 *  none
 *
 * Return:
 *  none
 *
 *****************************************************************************/
static void Process_Wakeup_Sequence(void)
{
    /* Allow HPBGR to settle to 0.1% accuracy */
    Cy_SysLib_DelayUs(HPBGR_SETTLE_DELAY_US);

    Cy_DSADC_EnableAchan(PACSS_ACHAN0);

    /* Allow Anti-Aliasing Filter to settle */
    Cy_SysLib_DelayUs(AAF_SETTLE_DELAY_US);

    /* Start conversion for current measurement */
    Cy_DSADC_StartConversionAchan(PACSS_ACHAN0);

    /* Ignore ADC result until Finite Impulse Response (FIR) filters are settled */
    Settle_FIR_filter();
}

/******************************************************************************
 * Function Name: Dchan0_ISR
 ******************************************************************************
 * Summary:
 *  ISR for DCHAN0 data valid interrupt.
 *  Sets g_currentDataValid flag when new ADC data is available.
 *
 * Parameters:
 *  none
 *
 * Return:
 *  none
 *
 ******************************************************************************/
static void Dchan0_ISR(void)
{
    uint32_t intrStatusDchan0 = Cy_DSADC_GetInterruptStatus(PACSS_DCHAN0);
    if(CY_DSADC_DCHAN_INTR_DATA_VAL == (CY_DSADC_DCHAN_INTR_DATA_VAL & intrStatusDchan0))
    {
        g_currentDataValid = true;
    }

    Cy_DSADC_ClearInterrupt(PACSS_DCHAN0, CY_DSADC_INTR_MASK);
}

/******************************************************************************
 * Function Name: Wdt_ISR
 ******************************************************************************
 * Summary:
 *  ISR for WDT interrupt.
 *  Clears the watchdog interrupt to allow periodic wakeup from DEEPSLEEP.
 *
 * Parameters:
 *  none
 *
 * Return:
 *  none
 *
 *****************************************************************************/
static void Wdt_ISR(void)
{
    /* Just clear interrupt for periodic wakeup from DEEPSLEEP */
    Cy_WDT_ClearInterrupt();
}

/******************************************************************************
 * Function Name: Enable_DSADC_Data_Valid_Intr
 ******************************************************************************
 * Summary:
 *  Enables the DSADC data valid interrupt
 *
 * Parameters:
 *  none
 *
 * Return:
 *  none
 *
 *****************************************************************************/
static void Enable_DSADC_Data_Valid_Intr(void)
{
    Cy_SysInt_Init(&dchan0IntrConfig, Dchan0_ISR);
    NVIC_EnableIRQ(dchan0IntrConfig.intrSrc);
    Cy_DSADC_SetInterruptMask(PACSS_DCHAN0, CY_DSADC_DCHAN_INTR_DATA_VAL);
}

/******************************************************************************
 * Function Name: Enable_WDT_Periodic_Intr
 ******************************************************************************
 * Summary:
 *  Enables the WDT periodic interrupt for wakeup from DEEPSLEEP
 *
 * Parameters:
 *  none
 *
 * Return:
 *  none
 *
 *****************************************************************************/
static void Enable_WDT_Periodic_Intr(void)
{
    /* Enable WDT interrupt */
    Cy_SysInt_Init(&wdtIntrConfig, Wdt_ISR);
    NVIC_EnableIRQ(wdtIntrConfig.intrSrc);

    /* Unmask the WDT interrupt */
    Cy_WDT_UnmaskInterrupt();

    /* Unlock register protection, enable WDT, then re-lock */
    Cy_WDT_Unlock();
    Cy_WDT_Enable();
    while(false == Cy_WDT_IsEnabled());
    Cy_WDT_Lock();
}

/******************************************************************************
 * Function Name: Calibrate_Gain_Level_All
 ******************************************************************************
 * Summary:
 *  Calibrate the gain and the offset correction values for every gain level
 *
 * Parameters:
 *  uint32_t onDieTemp - On-die temperature in 12.20 fixed point format
 *
 * Return:
 *  none
 *
 *****************************************************************************/
static void Calibrate_Gain_Level_All(uint32_t onDieTemp)
{
    /* Calibrate AGC gain level */
    Cy_DSADC_CalibrateAgcGainLevel(PACSS_MMIO, CY_DSADC_ACHAN0_2TEMP_GAIN_2X,   0, onDieTemp);
    Cy_DSADC_CalibrateAgcGainLevel(PACSS_MMIO, CY_DSADC_ACHAN0_2TEMP_GAIN_4X,   1, onDieTemp);
    Cy_DSADC_CalibrateAgcGainLevel(PACSS_MMIO, CY_DSADC_ACHAN0_2TEMP_GAIN_8X,   2, onDieTemp);
    Cy_DSADC_CalibrateAgcGainLevel(PACSS_MMIO, CY_DSADC_ACHAN0_2TEMP_GAIN_16X,  3, onDieTemp);
    Cy_DSADC_CalibrateAgcGainLevel(PACSS_MMIO, CY_DSADC_ACHAN0_2TEMP_GAIN_32X,  4, onDieTemp);
    Cy_DSADC_CalibrateAgcGainLevel(PACSS_MMIO, CY_DSADC_ACHAN0_2TEMP_GAIN_64X,  5, onDieTemp);
    Cy_DSADC_CalibrateAgcGainLevel(PACSS_MMIO, CY_DSADC_ACHAN0_2TEMP_GAIN_128X, 6, onDieTemp);
    Cy_DSADC_CalibrateAgcGainLevel(PACSS_MMIO, CY_DSADC_ACHAN0_2TEMP_GAIN_256X, 7, onDieTemp);
    Cy_DSADC_CalibrateAgcGainLevel(PACSS_MMIO, CY_DSADC_ACHAN0_2TEMP_GAIN_512X, 8, onDieTemp);

    /* Calibrate gain level for fixed gain level */
    Cy_DSADC_CalibrateAchan0_2TempTrim(PACSS_DCHAN0, CY_DSADC_ACHAN0_2TEMP_GAIN_2X, onDieTemp);
}

/******************************************************************************
 * Function Name: Settle_FIR_filter
 ******************************************************************************
 * Summary:
 *  Discard first several (number of FIR taps) measurements to settle FIR filter
 *  for DCHAN0
 *
 * Parameters:
 *  none
 *
 * Return:
 *  none
 *
 *****************************************************************************/
static void Settle_FIR_filter(void)
{
    uint32_t currentFilterSettle = 0U;

    /* Check if FIR is configured for both DCHAN0 */
    if(NULL != DCHAN0_channel_config.fir)
    {
        /* ADC results are discarded until FIR filters are settled */
        while(currentFilterSettle < DCHAN0_channel_config.fir->numTaps + 1u)
        {
            if(g_currentDataValid)
            {
                g_currentDataValid = false;
                currentFilterSettle++;
            }
        }
    }
}

/******************************************************************************
 * Function Name: Get_Current_Result
 ******************************************************************************
 * Summary:
 *  Returns acquired voltage value from current channel (ACHAN0/DCHAN0)
 *  and calculates current value across shunt resistor.
 *
 * Parameters:
 *  float *acquiredVoltage
 *  float *current
 *
 * Return:
 *  none
 *
 *****************************************************************************/
static void Get_Current_Result(float *acquiredVoltage, float *current)
{
    /* Get raw ADC result */
    int32_t currentChannelResult = Cy_DSADC_GetResult(PACSS_DCHAN0);

    /* Convert to millivolts */
    *acquiredVoltage = (float)Cy_DSADC_CountsTo_mVolts(currentChannelResult,
                                                       VREFH_VOLTAGE,
                                                       CY_DSADC_ANALOG_GAIN_DCHAN0,
                                                       &DCHAN0_channel_config);

    /* Derivation of current value across shunt resistor */
    *current = (float)((*acquiredVoltage) / SHUNT_RESISTANCE);
}

/* [] END OF FILE */
