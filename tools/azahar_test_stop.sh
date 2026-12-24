#!/bin/sh
# ends only the test copy of Azahar under C:\Users\user\nsmbw_test (started by Claude), never wauwau's; AZ_TEST=two: only the second one
powershell.exe -NoProfile -Command "Get-Process azahar -ErrorAction SilentlyContinue | Where-Object { \$_.Path -like 'C:\Users\user\nsmbw_test\\${AZ_TEST:+$AZ_TEST\\}azahar\*' } | ForEach-Object { 'ending test Azahar ' + \$_.Id; Stop-Process -Id \$_.Id -Force }"
