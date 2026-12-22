FROM mcr.microsoft.com/playwright/python:v1.49.0-noble

WORKDIR /app
COPY requirements.txt .
RUN pip install --no-cache-dir -r requirements.txt
COPY server.py .

ENV PORT=8090
ENV VIEW_W=640
ENV VIEW_H=436
EXPOSE 8090
CMD ["python", "server.py"]
