#!/bin/sh
printf 'Content-Type: text/plain; charset=utf-8\r\n\r\n'
echo "CGI environment seen by $0"
echo
for name in GATEWAY_INTERFACE SERVER_SOFTWARE SERVER_PROTOCOL SERVER_NAME SERVER_PORT \
	REQUEST_METHOD REQUEST_URI SCRIPT_NAME QUERY_STRING REMOTE_ADDR CONTENT_TYPE CONTENT_LENGTH; do
	eval "value=\${$name}"
	printf '%-18s = %s\n' "$name" "$value"
done
if [ "$REQUEST_METHOD" = POST ] && [ -n "$CONTENT_LENGTH" ]; then
	echo
	echo "stdin body:"
	head -c "$CONTENT_LENGTH"
	echo
fi
