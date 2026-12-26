# A run of the real card, saved and shown by `nict trace`. Its exit code is 0 only if each
# trace record is the one that the device saw, with the time of its pass.
#
# cmake -D PROGRAM=random_host -D SOURCE=directory -D OUTPUT=directory -P this file
file(REMOVE_RECURSE ${OUTPUT})
# Too short for the counts of the plan, so the run is an ERROR in itself.
execute_process(COMMAND ${PROGRAM} run --profile small --seeds 17 --steps 1500 --record
    --output ${OUTPUT} OUTPUT_QUIET)
execute_process(COMMAND ${PROGRAM} replay ${OUTPUT}/small-17/record.jsonl --save ${OUTPUT}/saved
    COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND ${CMAKE_COMMAND} -E env PYTHONPATH=${SOURCE}/tools
    python3 -m nict trace ${OUTPUT}/saved/firmware.bin
    COMMAND_ERROR_IS_FATAL ANY)
