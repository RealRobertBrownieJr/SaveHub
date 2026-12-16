FROM python:3.13-slim

WORKDIR /app
COPY server.py /app/server.py

ENV PYTHONUNBUFFERED=1
VOLUME ["/data"]
EXPOSE 8787

CMD ["python", "server.py", "--host", "0.0.0.0", "--port", "8787", "--data", "/data"]
