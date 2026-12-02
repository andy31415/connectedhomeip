/*
 *
 *    Copyright (c) 2026 Project CHIP Authors
 *    All rights reserved.
 *
 *    Licensed under the Apache License, Version 2.0 (the "License");
 *    you may not use this file except in compliance with the License.
 *    You may obtain a copy of the License at
 *
 *        http://www.apache.org/licenses/LICENSE-2.0
 *
 *    Unless required by applicable law or agreed to in writing, software
 *    distributed under the License is distributed on an "AS IS" BASIS,
 *    WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *    See the License for the specific language governing permissions and
 *    limitations under the License.
 */

#pragma once

#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <lib/core/CHIPError.h>

#include <algorithm>
#include <cstdint>

namespace chip::app {

/**
 * Manages a pinned FreeRTOS task whose stack resides in PSRAM and whose TCB resides
 * in internal DRAM, performing safe SMP self-suspension and teardown before freeing
 * stack and TCB memory.
 */
class PsramStaticTask
{
public:
    using EntryFn = void (*)(void *);

    PsramStaticTask()                                    = default;
    ~PsramStaticTask() { JoinAndFree(); }
    PsramStaticTask(const PsramStaticTask &)             = delete;
    PsramStaticTask & operator=(const PsramStaticTask &) = delete;

    bool IsRunning() const { return mHandle != nullptr; }

    CHIP_ERROR Start(const char * name, uint32_t stackBytes, UBaseType_t priority, BaseType_t core, EntryFn entry, void * arg)
    {
        if (mHandle != nullptr)
        {
            return CHIP_ERROR_INCORRECT_STATE;
        }
        if (entry == nullptr || stackBytes < sizeof(StackType_t))
        {
            return CHIP_ERROR_INVALID_ARGUMENT;
        }

        mEntry   = entry;
        mArg     = arg;
        mDoneSem = xSemaphoreCreateBinary();
        mStack   = static_cast<StackType_t *>(heap_caps_malloc(stackBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        mTcb     = static_cast<StaticTask_t *>(heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (mDoneSem == nullptr || mStack == nullptr || mTcb == nullptr)
        {
            FreeResources();
            return CHIP_ERROR_NO_MEMORY;
        }

        mHandle = xTaskCreateStaticPinnedToCore(Trampoline, name, stackBytes / sizeof(StackType_t), this, priority, mStack, mTcb,
                                                core);
        if (mHandle == nullptr)
        {
            FreeResources();
            return CHIP_ERROR_NO_MEMORY;
        }

        return CHIP_NO_ERROR;
    }

    /**
     * Waits for the task entry function to return and self-suspend, deletes the task,
     * and frees its semaphore, PSRAM stack, and internal TCB. Callers must signal the
     * task to exit before calling JoinAndFree().
     */
    void JoinAndFree()
    {
        if (mHandle != nullptr)
        {
            if (mDoneSem != nullptr)
            {
                xSemaphoreTake(mDoneSem, portMAX_DELAY);
            }
            // Wait until the worker suspends itself and its core finishes switching off the static stack
            // before deleting the task and freeing its stack/TCB memory. Wait at least 2 ticks so a
            // full RTOS tick always elapses even if called just before a tick boundary.
            while (eTaskGetState(mHandle) != eSuspended)
            {
                vTaskDelay(1);
            }
            vTaskDelay(std::max<TickType_t>(2, pdMS_TO_TICKS(10) + 1));
            vTaskDelete(mHandle);
            mHandle = nullptr;
        }
        FreeResources();
    }

private:
    static void Trampoline(void * arg)
    {
        auto * self = static_cast<PsramStaticTask *>(arg);
        self->mEntry(self->mArg);
        // Suspend only after mEntry returns so all C++ stack locals have been destroyed before vTaskDelete().
        xSemaphoreGive(self->mDoneSem);
        vTaskSuspend(nullptr);
    }

    void FreeResources()
    {
        if (mDoneSem != nullptr)
        {
            vSemaphoreDelete(mDoneSem);
            mDoneSem = nullptr;
        }
        if (mStack != nullptr)
        {
            heap_caps_free(mStack);
            mStack = nullptr;
        }
        if (mTcb != nullptr)
        {
            heap_caps_free(mTcb);
            mTcb = nullptr;
        }
        mEntry = nullptr;
        mArg   = nullptr;
    }

    EntryFn mEntry             = nullptr;
    void * mArg                = nullptr;
    TaskHandle_t mHandle       = nullptr;
    StackType_t * mStack       = nullptr;
    StaticTask_t * mTcb        = nullptr;
    SemaphoreHandle_t mDoneSem = nullptr;
};

} // namespace chip::app
