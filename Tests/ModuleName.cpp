/*
 * If not stated otherwise in this file or this component's LICENSE file the
 * following copyright and licenses apply:
 *
 * Copyright 2024 RDK Management
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <core/core.h>

// Thunder core headers reference Core::System::MODULE_NAME from inline code.
// The L1/L2 test libraries have no Module.cpp of their own, so define just the name
// symbol (e.g. Plugin_L2TestsDD, set through the MODULE_NAME compile definition) to keep them linkable and loadable.
MODULE_NAME_ARCHIVE_DECLARATION
