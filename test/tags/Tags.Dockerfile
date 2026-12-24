ARG BASE_TAG=3.20
#   ^ definition.variable
FROM alpine:${BASE_TAG} AS fetch
#             ^ reference.variable
#                          ^ definition.module
ENV MODE=fast LEVEL=2
#   ^ definition.variable
#             ^ definition.variable
RUN true
EXPOSE $MODE
#       ^ reference.variable
