#pragma once
#ifdef __cplusplus
extern "C" {
#endif
void exp_hook_out(void *tcb);
void exp_hook_in(void *tcb);
void exp_hook_ready(void *tcb);
#ifdef __cplusplus
}
#endif

#define traceTASK_SWITCHED_OUT()  exp_hook_out((void *)pxCurrentTCBs[portGET_CORE_ID()])
#define traceTASK_SWITCHED_IN()   exp_hook_in((void *)pxCurrentTCBs[portGET_CORE_ID()])
#define traceMOVED_TASK_TO_READY_STATE( pxTCB )  exp_hook_ready((void *)(pxTCB))
